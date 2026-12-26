// The files a game and the settings window share in one user folder (settings_runtime.cpp): each
// game writes its own, the window follows one game (and shows its Month folders default), a game that
// stops writing shows no readings,
// a window the launcher opened shows no readings once its game exits, and a Reset request runs
// once and never after it expires.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_options.h"
#include "settings_runtime.h"
#include "phob.h"
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <thread>

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace std::chrono_literals;
namespace runtime = gx::settings_runtime;
// Stand-ins for other games: two running, one finished.
constexpr unsigned long kOlderGame = 101, kNewerGame = 102, kFinishedGame = 103;
std::set<unsigned long> running = {kOlderGame, kNewerGame};
double own_adapter_rate = 0.0;   // the window's own adapter, once it has one
std::atomic<int> resets{0};
bool passed = true;
// The window tests hold the clock (fixture_timestamp), so freshness follows their steps, not how long
// a busy PC takes between them. 0: the real clock, which the game test's two processes share.
uint64_t held_ms = 0;

uint64_t now_ms() { return held_ms ? held_ms : std::chrono::system_clock::now().time_since_epoch() / 1ms; }

void check(bool condition, const char* message) {
  if (condition) return;
  std::fprintf(stderr, "FAIL: %s\n", message);
  passed = false;
}

struct Folder {
  fs::path path = fs::temp_directory_path() / ("settings-runtime-test-" + std::to_string(GetCurrentProcessId()));
  Folder() {
    fs::remove_all(path);
    fs::create_directories(path);
  }
  ~Folder() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }
  void write(const std::string& name, const Json& data) const { std::ofstream(path / name) << data; }
  Json read(const std::string& name) const {
    std::ifstream in(path / name);
    return in ? Json::parse(in, nullptr, false) : Json{};
  }
};

std::string named(const char* prefix, unsigned long pid) { return prefix + std::to_string(pid) + ".json"; }

template <typename Predicate>
bool wait_for(const Predicate& predicate) {
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (!predicate()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(20ms);
  }
  return true;
}

int run_child(const std::wstring& mode, const fs::path& path, const std::wstring& extra = {}) {
  wchar_t exe[32768]{};
  if (!GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)))) return -1;
  auto command = L"\"" + std::wstring(exe) + L"\" " + mode + L" \"" + path.wstring() + L"\" " + extra;
  STARTUPINFOW startup{sizeof(startup)};
  PROCESS_INFORMATION child{};
  if (!CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                      &startup, &child)) return -1;
  CloseHandle(child.hThread);
  DWORD exit_code = static_cast<DWORD>(-1);
  if (WaitForSingleObject(child.hProcess, 5000) == WAIT_OBJECT_0) {
    GetExitCodeProcess(child.hProcess, &exit_code);
  } else {
    TerminateProcess(child.hProcess, 1);
    WaitForSingleObject(child.hProcess, 1000);
  }
  CloseHandle(child.hProcess);
  return static_cast<int>(exit_code);
}

// A game's two files, as the settings worker writes them. `month`: the game's Month
// folders default (an older game's file has none).
void publish_game(const Folder& folder, unsigned long pid, uint64_t session, gx::RenderApi renderer,
                  int stick_x, uint64_t updated, std::optional<bool> month = {}) {
  Json graphics = {{"version", 1}, {"pid", pid}, {"session", session}, {"renderer", int(renderer)}};
  if (month) graphics["replay_month_folders"] = *month;
  folder.write(named("settings-runtime-", pid), graphics);
  const Json pad = {0, stick_x, 0, 0, 0, 0, 0, 0, 0, 0};
  folder.write(named("settings-adapter-", pid),
               {{"pid", pid}, {"session", session}, {"updated", updated}, {"mask", 1},
                {"pads", {pad, pad, pad, pad}}, {"rate", 1000.0}});
}

// The window: the newest live game unless F1 named one; a finished game's files are cleaned up;
// a game that stops writing shows no readings.
void window_follows_one_game() {
  const Folder folder;
  const uint64_t start = held_ms = now_ms();
  publish_game(folder, kOlderGame, start - 3000, gx::RenderApi::D3D11, 20, start, true);
  publish_game(folder, kNewerGame, start - 2000, gx::RenderApi::Vulkan, 30, start, false);
  publish_game(folder, kFinishedGame, start - 1000, gx::RenderApi::D3D12, 40, start, true);
  runtime::configure(folder.path.u8string(), true);
  runtime::poll_panel();
  host::PadState pads[4]{};
  check(runtime::graphics() && runtime::graphics()->renderer == gx::RenderApi::Vulkan,
        "the window did not show the newest running game's graphics");
  check(runtime::followed_replay_month_folders() == false,
        "the window did not show the Month folders default of the game it follows");
  check(runtime::poll_adapter(pads) == 1 && pads[0].stick_x == 30,
        "the window did not show the newest running game's adapter");
  check(!fs::exists(folder.path / named("settings-adapter-", kFinishedGame)) &&
        !fs::exists(folder.path / named("settings-runtime-", kFinishedGame)),
        "a finished game's files were not cleaned up");
  check(fs::exists(folder.path / named("settings-adapter-", kOlderGame)) &&
        fs::exists(folder.path / named("settings-runtime-", kOlderGame)),
        "a running game's files were removed");
  check(folder.read("settings-runtime.json").value("pid", 0ul) == kFinishedGame,
        "the finished game's graphics were not kept as the last ones");

  runtime::follow_game(kOlderGame);   // F1 in the older game
  std::this_thread::sleep_for(std::chrono::milliseconds(runtime::kAdapterPollMs + 8));
  runtime::poll_panel();
  check(runtime::graphics() && runtime::graphics()->renderer == gx::RenderApi::D3D11,
        "the window did not show the game F1 opened it from");
  check(runtime::followed_replay_month_folders() == true,
        "an open window brought forward by F1 kept the Month folders default of the game it followed before");
  check(runtime::poll_adapter(pads) == 1 && pads[0].stick_x == 20 && !runtime::adapter_readings_stale(),
        "the window did not show the adapter of the game F1 opened it from");

  // The older game stops writing: after the freshness limit nothing of its last readings shows.
  held_ms += runtime::kFreshMs + 1;
  std::this_thread::sleep_for(std::chrono::milliseconds(runtime::kAdapterPollMs + 10));
  runtime::poll_panel();
  pads[0] = {};
  check(runtime::adapter_readings_stale(), "a game that stopped writing was not marked as having no readings");
  check(runtime::poll_adapter(pads) == 0 && pads[0].stick_x == 0 && runtime::adapter_rate() == 0.0,
        "a game that stopped writing still showed its last readings");
  check(!runtime::reset_adapter(), "a Reset was sent to a game that stopped writing");
}

// A window the launcher opened outlives the game whose F1 brought it forward: when that game exits
// the window shows no readings, follows the next game that runs, and its own adapter's readings
// end the "No readings".
void launcher_window_outlives_its_game() {
  const Folder folder;
  const uint64_t start = held_ms = now_ms();
  publish_game(folder, kOlderGame, start - 3000, gx::RenderApi::D3D11, 20, start);
  runtime::configure(folder.path.u8string(), true);   // the launcher opened it: no game named
  runtime::follow_game(kOlderGame);                    // F1 in that game
  runtime::poll_panel();
  host::PadState pads[4]{};
  check(runtime::followed_game() == kOlderGame && runtime::poll_adapter(pads) == 1 && pads[0].stick_x == 20 &&
        !runtime::adapter_readings_stale(), "the window did not show the game F1 brought it forward from");

  running.erase(kOlderGame);   // the game exits
  std::this_thread::sleep_for(std::chrono::milliseconds(runtime::kRuntimePollMs + 15));
  runtime::poll_panel();
  pads[0] = {};
  check(runtime::adapter_readings_stale(), "the window did not show No readings once its game exited");
  check(runtime::poll_adapter(pads) == 0 && pads[0].stick_x == 0 && runtime::adapter_rate() == 0.0,
        "the window still showed the readings of a game that exited");
  check(runtime::followed_game() == 0, "the window kept following a game that exited");
  check(!runtime::followed_replay_month_folders(), "the window kept the Month folders default of a game that exited");
  check(!fs::exists(folder.path / named("settings-adapter-", kOlderGame)), "the exited game's files were not cleaned up");

  const uint64_t later = now_ms();
  publish_game(folder, kNewerGame, later - 100, gx::RenderApi::Vulkan, 30, later);   // a game starts
  std::this_thread::sleep_for(std::chrono::milliseconds(runtime::kRuntimePollMs + 15));
  runtime::poll_panel();
  check(runtime::poll_adapter(pads) == 1 && pads[0].stick_x == 30 && !runtime::adapter_readings_stale(),
        "the window did not follow the next game that ran");

  running.erase(kNewerGame);   // that one exits too, and the window's own adapter starts reporting
  std::this_thread::sleep_for(std::chrono::milliseconds(runtime::kRuntimePollMs + 15));
  runtime::poll_panel();
  check(runtime::adapter_readings_stale(), "the window did not show No readings once the next game exited");
  own_adapter_rate = 1000.0;
  runtime::poll_panel();
  check(!runtime::adapter_readings_stale() && runtime::adapter_rate() == 1000.0,
        "the window's own adapter readings did not end the No readings");
}

// The game: its own files only; each Reset request runs once and an expired one never.
void game_runs_each_reset_once() {
  const Folder folder;
  const unsigned long pid = GetCurrentProcessId();
  const Json other = {{"pid", kOlderGame}, {"session", 1}, {"updated", now_ms()}, {"mask", 0}};
  folder.write(named("settings-adapter-", kOlderGame), other);
  runtime::configure(folder.path.u8string(), false);
  host::options.replay_month_folders_launch = true;   // started with --replay-month-folders
  own_adapter_rate = 1000.0;
  host::PadState pads[4]{};
  pads[0].stick_x = 42;
  runtime::note_adapter(1, pads);
  runtime::start();
  struct StopWorker { ~StopWorker() { runtime::shutdown(1); } } stop_worker;
  runtime::publish_graphics(gx::RenderApi::D3D12);
  const auto adapter_file = named("settings-adapter-", pid);
  const auto graphics_file = named("settings-runtime-", pid);
  check(wait_for([&] { return fs::exists(folder.path / graphics_file); }),
        "the game did not publish graphics");
  check(!fs::exists(folder.path / adapter_file), "the game published adapter data with no watch");
  check(run_child(L"controls-panel", folder.path, std::to_wstring(pid)) == 0,
        "the watching Controls panel did not receive readings, Phob data, and Reset acknowledgement");
  Json adapter;
  // A heartbeat can replace the file while the reader opens it.
  check(wait_for([&] {
    adapter = folder.read(adapter_file);
    return adapter.is_object();
  }) && adapter.value("pid", 0ul) == pid, "the game did not write its files under its own process ID");
  if (!adapter.is_object() || adapter.value("pid", 0ul) != pid) return;
  check(folder.read(named("settings-runtime-", pid)).value("replay_month_folders", false),
        "the game did not publish its Month folders default for a settings window following it");
  check(folder.read(named("settings-adapter-", kOlderGame)) == other, "the game changed another running game's file");

  const auto watch_file = named("settings-adapter-watch-", pid);
  const auto request = [&](const Json& session, const std::string& id, uint64_t issued) {
    folder.write(named("settings-adapter-reset-", pid), {{"pid", pid}, {"session", session}, {"id", id}, {"issued", issued}});
    // A pass can read the request just before this write and stamp just after it, so wait for the
    // next heartbeat too; keep watching meanwhile, as a window does (an old watch stops heartbeats).
    uint64_t seen = now_ms();
    const auto heartbeat = [&] {
      folder.write(watch_file, {{"pid", pid}, {"updated", now_ms()}});
      const auto snapshot = folder.read(adapter_file);
      const uint64_t updated = snapshot.is_object() ? snapshot.value("updated", uint64_t{0}) : 0;
      return updated > seen && (seen = updated, true);
    };
    check(wait_for(heartbeat) && wait_for(heartbeat), "the adapter worker did not publish a heartbeat after a Reset request");
  };
  request(adapter["session"], "expired", now_ms() - runtime::kResetExpiryMs - 1000);
  check(resets == 1, "an expired Reset request ran");
  request(adapter["session"].get<uint64_t>() + 1, "other-session", now_ms());
  check(resets == 1, "a Reset request for another session of the game ran");
  request(adapter["session"], "first", now_ms());
  request(adapter["session"], "second", now_ms());
  request(adapter["session"], "first", now_ms());
  check(resets == 3, "a Reset request was dropped, or an earlier one ran again");
  folder.write(watch_file, {{"pid", pid}, {"updated", now_ms() - runtime::kFreshMs - 1}});
  std::this_thread::sleep_for(std::chrono::milliseconds(runtime::kRuntimePollMs + 15));  // allow the worker to notice the expired watch
  const auto last = folder.read(adapter_file);
  std::this_thread::sleep_for(std::chrono::milliseconds(runtime::kRuntimePollMs + 15));  // a heartbeat would have changed the file
  check(folder.read(adapter_file) == last, "adapter writes continued after the watch expired");
  folder.write(watch_file, {{"pid", pid}, {"updated", now_ms()}});
  check(wait_for([&] {
    const auto snapshot = folder.read(adapter_file);
    return snapshot.is_object() && snapshot != last;
  }), "a new watch did not restart adapter writes");
}

bool controls_panel(const fs::path& path, unsigned long game) {
  runtime::configure(path.u8string(), true, game);
  if (!wait_for([] {
    runtime::poll_panel();
    host::PadState pads[4]{};
    host::GCScopeSample sample{};
    host::phob::HardwareInput raw{};
    return runtime::poll_adapter(pads) == 1 && pads[0].stick_x == 42 &&
        runtime::adapter_rate() == 1000.0 && !runtime::adapter_readings_stale() &&
        runtime::adapter_scope(0, &sample, 1) == 1 && sample.raw_ax == 25 &&
        runtime::adapter_raw(0, raw) && raw.ax == 154;
  })) return false;
  return runtime::reset_adapter() && wait_for([] {
    runtime::poll_panel();
    return runtime::adapter_reset_pending();
  });
}

}  // namespace

// What settings_runtime.cpp needs from the rest of the game.
namespace host {
Options options;
void log(const char*, ...) {}
void* window_native() { return nullptr; }
bool settings_process_alive(unsigned long pid) {
  if (running.count(pid) || pid == GetCurrentProcessId()) return true;
  // Child panel and game use real process IDs; fake game IDs must stay deterministic.
  if (pid == kOlderGame || pid == kNewerGame || pid == kFinishedGame) return false;
  HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
  if (!process) return false;
  const bool alive = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
  CloseHandle(process);
  return alive;
}
bool settings_game_alive(unsigned long pid, uint64_t) { return settings_process_alive(pid); }
namespace user_data { fs::path generated_fallback() { return {}; } }
void gcadapter_shutdown() {}
uint32_t gcadapter_poll(PadState[4]) { return 0; }
double gcadapter_poll_rate_hz() { return own_adapter_rate; }
std::string gcadapter_problem() { return {}; }
bool gcadapter_reset_pending() { return resets != 0; }
bool gcadapter_request_reset() { ++resets; return true; }
int gcadapter_scope(int, GCScopeSample* out, int) {
  out[0] = {};
  out[0].time_us = 1;
  out[0].raw_ax = 25;
  return 1;
}
bool gcadapter_phob_raw(int, phob::HardwareInput& raw) { raw = {}; raw.ax = 154; return true; }
}  // namespace host

namespace gx {
uint64_t settings_runtime::fixture_timestamp() { return now_ms(); }
int vulkan_failed_starts() { return 0; }
void vulkan_set_shader_cache(const std::string&) {}
std::string vulkan_shader_cache() { return {}; }
void vulkan_forget_failed_starts() {}
}  // namespace gx

int wmain(int argc, wchar_t** argv) {
  const std::wstring which = argc >= 2 ? argv[1] : L"";
  if (which == L"controls-panel" && argc == 4)
    return controls_panel(argv[2], std::stoul(argv[3])) ? 0 : 1;
  if (which == L"window") window_follows_one_game();
  else if (which == L"launcher") launcher_window_outlives_its_game();
  else if (which == L"game") {
    game_runs_each_reset_once();
  } else return 2;
  if (passed) std::printf("settings_runtime %ls: ok\n", which.c_str());
  return passed ? 0 : 1;
}
