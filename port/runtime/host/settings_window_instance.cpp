// SPDX-License-Identifier: GPL-2.0-or-later
#include "settings_window_instance.h"
#include "window.h"
#include <chrono>
#include <filesystem>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <SDL.h>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <unistd.h>
#endif

namespace host {
namespace {
std::string window_key(const std::string& settings_path) {
  const auto path = std::filesystem::u8path(settings_path);
  std::error_code ec;
  const auto canonical = std::filesystem::weakly_canonical(std::filesystem::absolute(path, ec), ec);
  const auto resolved = ec ? path.lexically_normal() : canonical;
#ifdef _WIN32
  auto name = resolved.wstring();
  CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
  uint64_t hash = 14695981039346656037ull;
  for (wchar_t c : name) hash = (hash ^ c) * 1099511628211ull;
  return "NucleusUnlockedSettings-" + std::to_string(hash);
#else
  return resolved.string() + ".window";
#endif
}

#ifdef _WIN32
constexpr UINT kActivateSettings = WM_APP + 24;

bool activate(const std::string& key, unsigned long game_pid) {
  if (window_keep_hidden()) return false;
  struct Search { const char* key; HWND window = nullptr; };
  Search search{key.c_str()};
  EnumWindows([](HWND window, LPARAM data) -> BOOL {
    auto& search = *reinterpret_cast<Search*>(data);
    if (!GetPropA(window, search.key)) return TRUE;
    search.window = window;
    return FALSE;
  }, reinterpret_cast<LPARAM>(&search));
  if (!search.window) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(search.window, &pid);
  AllowSetForegroundWindow(pid);
  return PostMessageW(search.window, kActivateSettings, static_cast<WPARAM>(game_pid), 0) != 0;
}
#else
// Set by the signal, on whichever thread takes it, and read by pump() (lock-free, so signal-safe).
std::atomic<int> raise_pending{0};
std::atomic<int> requested_game{0};   // the game a queued signal named, or 0
static_assert(std::atomic<int>::is_always_lock_free);
void request_raise(int, siginfo_t* info, void*) {
  if (info && info->si_code == SI_QUEUE && info->si_value.sival_int > 0) requested_game.store(info->si_value.sival_int);
  raise_pending.store(1);
}

// The signal carries the game that asked (F1), as the Windows message's wparam does: the open
// window follows that game from then on. A plain raise (the launcher) names none.
bool activate(const std::string& key, unsigned long game_pid) {
  if (window_keep_hidden()) return false;
  const int fd = open(key.c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0) return false;
  // F_GETLK returns the PID of the process currently holding the dialog lock.
  struct flock lock{};
  lock.l_type = F_WRLCK;
  lock.l_whence = SEEK_SET;
  const bool found = fcntl(fd, F_GETLK, &lock) == 0 && lock.l_type != F_UNLCK && lock.l_pid > 0;
  close(fd);
  if (!found) return false;
#ifdef __APPLE__   // no sigqueue: a raise alone
  (void)game_pid;
  return kill(lock.l_pid, SIGUSR1) == 0;
#else
  sigval value{};
  value.sival_int = static_cast<int>(game_pid);
  return sigqueue(lock.l_pid, SIGUSR1, value) == 0;
#endif
}
#endif
}  // namespace

bool activate_settings_window(const std::string& settings_path, unsigned long game_pid) {
  return activate(window_key(settings_path), game_pid);
}

SettingsWindowInstance::SettingsWindowInstance(const std::string& settings_path, unsigned long game_pid)
    : key_(window_key(settings_path)), game_pid_(game_pid) {}

bool SettingsWindowInstance::acquire() {
#ifdef _WIN32
  if (mutex_) return true;
  const auto name = "Local\\" + key_;
  HANDLE mutex = CreateMutexA(nullptr, FALSE, name.c_str());
  if (!mutex) return false;
  // A second launch may arrive before the first has created its HWND.
  for (int attempts = 0; attempts < 150; ++attempts) {
    const auto result = WaitForSingleObject(mutex, 0);
    if (result == WAIT_OBJECT_0 || result == WAIT_ABANDONED) {
      mutex_ = mutex;
      return true;
    }
    if (result != WAIT_TIMEOUT || activate(key_, game_pid_)) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  CloseHandle(mutex);
  return false;
#else
  if (lock_ >= 0) return true;
  std::error_code ec;
  const auto parent = std::filesystem::path(key_).parent_path();
  if (!parent.empty()) std::filesystem::create_directories(parent, ec);
  if (ec) return false;
  struct sigaction action{};
  action.sa_sigaction = request_raise;
  sigemptyset(&action.sa_mask);
  action.sa_flags = SA_RESTART | SA_SIGINFO;
  if (sigaction(SIGUSR1, &action, nullptr) != 0) return false;
  const int fd = open(key_.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  if (fd < 0) return false;
  struct flock lock{};
  lock.l_type = F_WRLCK;
  lock.l_whence = SEEK_SET;
  for (int attempts = 0; attempts < 2; ++attempts) {
    if (fcntl(fd, F_SETLK, &lock) == 0) {
      lock_ = fd;
      return true;
    }
    if (activate(key_, game_pid_)) break;
  }
  close(fd);
  return false;
#endif
}

void SettingsWindowInstance::attach(void* window) {
  window_ = window;
#ifdef _WIN32
  SetPropA(static_cast<HWND>(window_), key_.c_str(), reinterpret_cast<HANDLE>(1));
#endif
}

unsigned long SettingsWindowInstance::pump() {
#ifndef _WIN32
  if (!raise_pending.exchange(0)) return 0;
  const int game = requested_game.exchange(0);
  if (window_ && !window_keep_hidden()) {
    auto* sdl = static_cast<SDL_Window*>(window_);
    SDL_RestoreWindow(sdl);
    SDL_RaiseWindow(sdl);
  }
  return game > 0 ? static_cast<unsigned long>(game) : 0;
#else
  return 0;
#endif
}

SettingsWindowInstance::~SettingsWindowInstance() {
#ifdef _WIN32
  if (window_) RemovePropA(static_cast<HWND>(window_), key_.c_str());
  if (mutex_) {
    ReleaseMutex(mutex_);
    CloseHandle(mutex_);
  }
#else
  if (lock_ >= 0) close(lock_);
#endif
}

bool settings_window_message(void* window, unsigned message, uintptr_t wparam, unsigned long* game_pid) {
#ifdef _WIN32
  if (message != kActivateSettings) return false;
  if (game_pid) *game_pid = static_cast<unsigned long>(wparam);
  if (IsWindowVisible(static_cast<HWND>(window))) show_settings_window(window);
  return true;
#else
  (void)window;
  (void)message;
  (void)wparam;
  (void)game_pid;
  return false;
#endif
}

#ifdef _WIN32
void show_settings_window(void* window) {
  if (window_keep_hidden()) return;
  const auto hwnd = static_cast<HWND>(window);
  ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
  if (SetForegroundWindow(hwnd)) return;

  // A launcher that only signals its standby event has not handed over
  // foreground permission. Join the current foreground input queue for the
  // activation, and then give each window its own queue again.
  const DWORD current = GetCurrentThreadId();
  const DWORD foreground = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
  if (foreground && foreground != current && AttachThreadInput(current, foreground, TRUE)) {
    SetForegroundWindow(hwnd);
    AttachThreadInput(current, foreground, FALSE);
  }
}
#endif

bool settings_process_alive(unsigned long pid) {
  if (!pid) return false;
#ifdef _WIN32
  const HANDLE handle = OpenProcess(SYNCHRONIZE, FALSE, pid);
  if (!handle) return GetLastError() == ERROR_ACCESS_DENIED;
  const bool alive = WaitForSingleObject(handle, 0) == WAIT_TIMEOUT;
  CloseHandle(handle);
  return alive;
#else
  return kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
}

bool settings_game_alive(unsigned long pid, uint64_t started_ms) {
#ifdef _WIN32
  if (!pid) return false;
  const HANDLE handle = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!handle) return GetLastError() == ERROR_ACCESS_DENIED;
  FILETIME created{}, exited{}, kernel{}, user{};
  bool alive = WaitForSingleObject(handle, 0) == WAIT_TIMEOUT;
  if (alive && GetProcessTimes(handle, &created, &exited, &kernel, &user)) {
    // The game wrote its start time after its process started. A process started later (to the
    // millisecond) is another one that was given the PID of a game that ended.
    const uint64_t ticks = (uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    const uint64_t created_ms = ticks / 10000 - 11644473600000ull;
    alive = created_ms <= started_ms;
  }
  CloseHandle(handle);
  return alive;
#else
  if (!settings_process_alive(pid)) return false;
#ifdef __linux__
  // As on Windows, by the process's start: field 22 of /proc/<pid>/stat, in clock ticks after boot
  // (to the tick, 10 ms). Unreadable: the process is alive, and that is all that is known.
  std::ifstream file("/proc/" + std::to_string(pid) + "/stat");
  std::string stat;
  std::getline(file, stat);
  const auto name_end = stat.rfind(')');   // field 2, the name, can hold spaces and ')'
  unsigned long long ticks = 0;
  if (name_end != std::string::npos) {
    std::istringstream fields(stat.substr(name_end + 1));
    std::string field;
    for (int i = 3; i <= 22 && fields >> field; ++i)
      if (i == 22) ticks = std::strtoull(field.c_str(), nullptr, 10);
  }
  const long hz = sysconf(_SC_CLK_TCK);
  timespec boot{}, real{};
  if (!ticks || hz <= 0 || clock_gettime(CLOCK_BOOTTIME, &boot) != 0 || clock_gettime(CLOCK_REALTIME, &real) != 0)
    return true;
  const auto ms = [](const timespec& t) { return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000; };
  const int64_t process_started = ms(real) - ms(boot) + int64_t(ticks * 1000 / static_cast<unsigned long long>(hz));
  return process_started <= int64_t(started_ms);
#else
  (void)started_ms;
  return true;
#endif
#endif
}
}  // namespace host
