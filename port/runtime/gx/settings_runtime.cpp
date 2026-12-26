// Atomic snapshots carry read-only game state. Each game writes files named with its own PID, so
// two games sharing a user folder never overwrite each other. The panel's one request, adapter
// reset, uses its own file, names the game session it was sent to, and expires.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_log.h"
#include "host_options.h"
#include "settings_runtime.h"
#include "gx_vulkan.h"
#include "phob.h"
#include "settings_window_instance.h"
#include "user_data.h"
#include "test_env.h"
#include "window.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <thread>
#include <tuple>
#include <unordered_set>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace gx::settings_runtime {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

// <prefix><pid>.json, written by that game (the watch and reset files: to that game).
constexpr char kGraphicsPrefix[] = "settings-runtime-";
constexpr char kAdapterPrefix[] = "settings-adapter-";
constexpr char kWatchPrefix[] = "settings-adapter-watch-";
constexpr char kResetPrefix[] = "settings-adapter-reset-";
// The newest finished game's graphics, for a window opened with no game running.
constexpr char kLastGraphics[] = "settings-runtime.json";
constexpr size_t kMaxGraphics = 512 * 1024, kMaxAdapter = 128 * 1024;

fs::path folder;
std::string explicit_dir;
bool is_panel = false;
uint64_t session = 0;
unsigned long process = 0;
// The panel's game: the one F1 opened it from, else the newest live one.
unsigned long preferred_game = 0, source_pid = 0;
uint64_t source_session = 0;
// A window a game's F1 started closes with the game it follows (settings_window.cpp). One the
// launcher opened outlives it: `game_gone` shows "No readings" until another game or the window's
// own adapter sends some.
bool started_by_game = false, game_gone = false;
std::optional<bool> followed_month_folders;   // the followed game's Month folders default
std::optional<Graphics> latest_graphics;
std::array<host::PadState, 4> adapter_pads{};
unsigned adapter_mask = 0;
std::mutex adapter_mutex;
using host::phob::HardwareInput;
std::array<std::vector<host::GCScopeSample>, 4> scopes;
std::array<std::optional<HardwareInput>, 4> raw;
uint64_t adapter_updated = 0;   // the source game's last reading, 0 before its first
uint64_t reset_sequence = 0;
double poll_rate = 0;
bool use_remote_adapter = false, adapter_stale = false, resetting = false;
std::string problem;

// Render-owned capabilities cross to the file worker as a small, coalesced snapshot.
std::mutex worker_mutex;
std::condition_variable worker_wake;
std::optional<Graphics> pending_graphics;
std::atomic<bool> worker_stopping{false};
bool worker_done = false;
std::thread worker;

void run_worker();

uint64_t timestamp() {
#ifdef MU_SETTINGS_RUNTIME_FIXTURE
  return fixture_timestamp();
#else
  return std::chrono::system_clock::now().time_since_epoch() / 1ms;
#endif
}

// Written at `time` and no older than `limit` now (a moment in the future counts as now).
bool fresh(uint64_t time, uint64_t now, uint64_t limit) {
  return time && time <= now + 250 && (time >= now || now - time <= limit);
}

std::string game_file(const char* prefix, unsigned long pid) {
  return prefix + std::to_string(pid) + ".json";
}

// The PID in "<prefix><pid>.json", else 0.
unsigned long file_pid(const std::string& name, const char* prefix) {
  const size_t start = std::strlen(prefix);
  if (name.size() <= start + 5 || name.compare(0, start, prefix) != 0 ||
      name.compare(name.size() - 5, 5, ".json") != 0) return 0;
  const char* first = name.data() + start;
  const char* last = name.data() + name.size() - 5;
  unsigned long pid = 0;
  const auto parsed = std::from_chars(first, last, pid);
  return parsed.ec == std::errc{} && parsed.ptr == last ? pid : 0;
}

Json load(const std::string& name, size_t max_bytes) {
  std::error_code ec;
  const auto path = folder / name;
  if (fs::file_size(path, ec) > max_bytes || ec) return {};
  std::ifstream in(path, std::ios::binary);
  return in ? Json::parse(in, nullptr, false) : Json{};
}

bool store(const std::string& name, const Json& value) {
  const auto path = folder / name;
  auto temporary = path;
  temporary += "." + std::to_string(process) + ".tmp";
  std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out << value;
  out.close();
  std::error_code ec;
  if (out) fs::rename(temporary, path, ec);
  if (out && !ec) return true;
  fs::remove(temporary, ec);
  return false;
}

void read_graphics(const Json& data) {
  if (!data.is_object() || data.value("version", 0) != 1) return;
  Graphics next;
  next.renderer = static_cast<RenderApi>(data.at("renderer").get<int>());
  next.vulkan_failed_starts = data.value("vulkan_failed_starts", 0);
  next.shader_cache = data.value("shader_cache", "");
  if (is_panel && next.vulkan_failed_starts && !next.shader_cache.empty()) {
    vulkan_set_shader_cache(next.shader_cache);
    next.vulkan_failed_starts = vulkan_failed_starts();
  }
  latest_graphics = std::move(next);
}

struct Game {
  unsigned long pid = 0;
  uint64_t session = 0;
  Json data;
};

// Every other live game's graphics snapshot. A finished game's files are removed; the newest
// finished graphics snapshot is kept as the last one.
std::vector<Game> scan_games() {
  std::vector<Game> live;
  Game newest_finished;
  std::vector<fs::path> finished;
  std::error_code ec;
  for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    const auto name = it->path().filename().u8string();
    if (name.rfind("settings-", 0) != 0) continue;
    if (const auto pid = file_pid(name, kGraphicsPrefix)) {
      if (pid == process) continue;
      Json data;
      try { data = load(name, kMaxGraphics); } catch (const Json::exception&) {}
      const uint64_t started = data.is_object() ? data.value("session", uint64_t{0}) : 0;
      if (started && host::settings_game_alive(pid, started)) {
        live.push_back({pid, started, std::move(data)});
        continue;
      }
      // Unreadable just now: leave a running process's file alone.
      if (!started && host::settings_process_alive(pid)) continue;
      if (started > newest_finished.session) newest_finished = {pid, started, std::move(data)};
      finished.push_back(it->path());
      continue;
    }
    for (const char* prefix : {kAdapterPrefix, kWatchPrefix, kResetPrefix}) {
      const auto pid = file_pid(name, prefix);
      if (!pid) continue;
      if (pid != process && !host::settings_process_alive(pid)) finished.push_back(it->path());
      break;
    }
  }
  bool kept = true;
  if (newest_finished.session) {
    Json last;
    try { last = load(kLastGraphics, kMaxGraphics); } catch (const Json::exception&) {}
    if (!last.is_object() || last.value("session", uint64_t{0}) < newest_finished.session)
      kept = store(kLastGraphics, newest_finished.data);
  }
  if (kept) {
    for (const auto& path : finished) {
      std::error_code ignored;
      fs::remove(path, ignored);
    }
  }
  return live;
}

Json last_graphics() {
  try { return load(kLastGraphics, kMaxGraphics); } catch (const Json::exception&) { return {}; }
}

void forget_adapter() {
  if (use_remote_adapter) host::log("settings: the game's adapter readings are gone");
  use_remote_adapter = adapter_stale = resetting = false;
  adapter_updated = 0;
  adapter_mask = 0;
  poll_rate = 0;
  problem.clear();
  scopes = {};
  raw = {};
}

// The panel follows one game: the one F1 opened it from, else the newest live one.
void select_game() {
  const auto games = scan_games();
  // The game F1 named has exited: a window the launcher opened follows the newest live game again.
  if (preferred_game && !started_by_game && !host::settings_process_alive(preferred_game)) preferred_game = 0;
  const Game* chosen = nullptr;
  for (const auto& game : games) {
    const bool better = preferred_game ? game.pid == preferred_game :
        (!chosen || std::tie(game.session, game.pid) > std::tie(chosen->session, chosen->pid));
    if (better) chosen = &game;
  }
  const unsigned long pid = chosen ? chosen->pid : 0;
  const uint64_t started = chosen ? chosen->session : 0;
  if (pid != source_pid || started != source_session) {
    // The game whose readings were shown has exited and no other game is running.
    const bool gone = !pid && source_pid && use_remote_adapter &&
        !host::settings_game_alive(source_pid, source_session);
    if (gone) host::log("settings: the game with process %lu has exited; no readings", source_pid);
    source_pid = pid;
    source_session = started;
    forget_adapter();
    game_gone = gone;
    latest_graphics.reset();
    if (pid) host::log("settings: showing the game with process %lu", pid);
  }
  followed_month_folders.reset();
  if (chosen && chosen->data.is_object()) {
    const auto month = chosen->data.find("replay_month_folders");
    if (month != chosen->data.end() && month->is_boolean()) followed_month_folders = month->get<bool>();
  }
  try {
    if (chosen) read_graphics(chosen->data);
    else read_graphics(last_graphics());
  } catch (const Json::exception&) {}
}

void read_adapter() {
  if (!source_pid) return;
  Json data;
  try { data = load(game_file(kAdapterPrefix, source_pid), kMaxAdapter); } catch (const Json::exception&) {}
  if (data.is_object() && data.value("pid", 0ul) == source_pid &&
      data.value("session", uint64_t{0}) == source_session) {
    const auto updated = data.value("updated", uint64_t{0});
    if (updated && updated != adapter_updated) {
      std::array<host::PadState, 4> pads{};
      for (size_t i = 0; i < pads.size(); ++i) {
        const auto& p = data.at("pads").at(i);
        pads[i] = {p.at(0).get<uint16_t>(), p.at(1).get<int8_t>(), p.at(2).get<int8_t>(),
                   p.at(3).get<int8_t>(), p.at(4).get<int8_t>(), p.at(5).get<uint8_t>(),
                   p.at(6).get<uint8_t>(), p.at(7).get<uint8_t>(), p.at(8).get<uint8_t>(), p.at(9).get<int8_t>()};
      }
      if (!use_remote_adapter) {
        if (!host::options.no_gc_adapter) host::gcadapter_shutdown();
        host::log("settings: reading the GameCube adapter from the game");
      }
      use_remote_adapter = true;
      adapter_mask = data.at("mask").get<unsigned>() & 15u;
      adapter_pads = pads;
      poll_rate = data.value("rate", 0.0);
      problem = data.value("problem", "");
      resetting = data.value("resetting", false);
      raw = {};
      if (data.contains("scope")) {
        for (int port = 0; port < 4; ++port) {
          auto& samples = scopes[port];
          if (resetting || !(adapter_mask & (1u << port))) samples.clear();
          for (const auto& s : data["scope"].at(port)) {
            if (!samples.empty() && static_cast<int32_t>(s.at(0).get<uint32_t>() - samples.back().time_us) <= 0) continue;
            samples.push_back({s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9],
                               s[10], s[11], s[12], s[13], s[14], s[15], s[16], s[17], s[18]});
          }
          if (samples.size() > 2048) samples.erase(samples.begin(), samples.end() - 2048);
          const auto& r = data.at("raw").at(port);
          if (r.is_array()) raw[port] = HardwareInput{r[0], r[1], r[2], r[3], r[4], r[5],
                                                     r[6], r[7], r[8], r[9], r[10]};
        }
      }
      adapter_updated = updated;
    }
  }
  // Once the game is the source, a game that stops writing shows no readings, not its last ones.
  const bool stale = use_remote_adapter && !fresh(adapter_updated, timestamp(), kFreshMs);
  if (stale && !adapter_stale) host::log("settings: no adapter readings from the game for %llu ms",
                                         static_cast<unsigned long long>(kFreshMs));
  adapter_stale = stale;
}
}  // namespace

void configure(const std::string& user_dir, bool panel, unsigned long game_pid) {
  explicit_dir = user_dir;
  is_panel = panel;
  preferred_game = panel ? game_pid : 0;
  started_by_game = preferred_game != 0;
  if (user_dir.empty() && host::test_env::agent_copy()) return;
  folder = user_dir.empty() ? host::user_data::generated_fallback() : fs::u8path(user_dir);
  if (folder.empty()) return;
  std::error_code ec;
  fs::create_directories(folder, ec);
  if (ec) { folder.clear(); return; }
#ifdef _WIN32
  process = GetCurrentProcessId();
#else
  process = getpid();
#endif
  session = timestamp();
  if (panel) {
    select_game();
    return;
  }
  // A game starts from what the newest game before it saw on this PC.
  const auto games = scan_games();
  Json newest = last_graphics();
  uint64_t newest_session = newest.is_object() ? newest.value("session", uint64_t{0}) : 0;
  for (const auto& game : games) {
    if (game.session > newest_session) {
      newest = game.data;
      newest_session = game.session;
    }
  }
  try { read_graphics(newest); } catch (const Json::exception&) {}
}

void start() {
  worker_stopping = false;
  worker_done = false;
  worker = std::thread([] {
    run_worker();
    {
      std::lock_guard<std::mutex> lock(worker_mutex);
      worker_done = true;
    }
    worker_wake.notify_all();
  });
}

void shutdown(int exit_code) {
  if (!worker.joinable()) return;
  {
    const auto deadline = Clock::now() + 500ms;
    std::unique_lock<std::mutex> lock(worker_mutex);
    worker_stopping = true;
    worker_wake.notify_all();
    if (!worker_wake.wait_until(lock, deadline, [] { return worker_done; })) {
      // A filesystem call can outlast the deadline. End the process without unloading
      // libraries or destroying the worker's state while it might still be using them.
#ifdef _WIN32
      TerminateProcess(GetCurrentProcess(), static_cast<UINT>(exit_code));
#endif
      std::_Exit(exit_code);
    }
  }
  worker.join();
}

const std::string& user_dir_argument() { return explicit_dir; }
const std::optional<Graphics>& graphics() { return latest_graphics; }

void follow_game(unsigned long game_pid) {
  if (!is_panel || !game_pid || game_pid == preferred_game) return;
  preferred_game = game_pid;
  if (!folder.empty()) select_game();
}
unsigned long followed_game() { return preferred_game; }
std::optional<bool> followed_replay_month_folders() { return followed_month_folders; }

void publish_graphics(RenderApi renderer) {
  if (folder.empty() || is_panel) return;
  static Clock::time_point next;
  const auto now = Clock::now();
  if (now < next) return;
  next = now + std::chrono::milliseconds(kRuntimePollMs);
  Graphics snapshot;
  snapshot.renderer = renderer;
  {
    std::lock_guard<std::mutex> lock(worker_mutex);
    pending_graphics = std::move(snapshot);
  }
  worker_wake.notify_one();
}

namespace {
void write_graphics(const Graphics& snapshot, Json& last) {
  Json data = {{"version", 1}, {"pid", process}, {"session", session},
               {"renderer", static_cast<int>(snapshot.renderer)},
               {"vulkan_failed_starts", vulkan_failed_starts()}, {"shader_cache", vulkan_shader_cache()},
               // What Month folders shows in a settings window following this game, while nothing is saved.
               {"replay_month_folders", host::options.replay_month_folders_launch}};
  if (data != last && store(game_file(kGraphicsPrefix, process), data)) last = std::move(data);
}
}  // namespace

void retry_vulkan(const RenderOptions& options) {
  vulkan_set_shader_cache(latest_graphics && !latest_graphics->shader_cache.empty() ?
      latest_graphics->shader_cache : options.shader_cache);
  vulkan_forget_failed_starts();
  if (latest_graphics) latest_graphics->vulkan_failed_starts = 0;
}

void poll_panel() {
  if (!is_panel) return;
  static Clock::time_point next_adapter, next_graphics;
  const auto now = Clock::now();
  if (now >= next_graphics) {
    next_graphics = now + std::chrono::milliseconds(kRuntimePollMs);
    if (!folder.empty()) {
      select_game();
      if (source_pid) store(game_file(kWatchPrefix, source_pid), {{"pid", process}, {"updated", timestamp()}});
    }
  }
  if (folder.empty()) return;
  if (now >= next_adapter) {
    next_adapter = now + std::chrono::milliseconds(kAdapterPollMs);
    try { read_adapter(); } catch (const Json::exception&) {
      adapter_stale = use_remote_adapter && !fresh(adapter_updated, timestamp(), kFreshMs);
    }
  }
  // After its game exited, the window takes the adapter back: its own readings end "No readings".
  if (game_gone && !use_remote_adapter && host::gcadapter_poll_rate_hz() > 0) game_gone = false;
}

uint32_t poll_adapter(host::PadState out[4]) {
  if (!use_remote_adapter) return host::gcadapter_poll(out);
  if (adapter_stale) return 0;
  if (out) for (int i = 0; i < 4; ++i) if (adapter_mask & (1u << i)) out[i] = adapter_pads[i];
  return adapter_mask;
}

void note_adapter(uint32_t mask, const host::PadState pads[4]) {
  if (folder.empty() || is_panel || host::options.no_gc_adapter) return;
  std::lock_guard<std::mutex> lock(adapter_mutex);
  adapter_mask = mask;
  std::copy_n(pads, adapter_pads.size(), adapter_pads.begin());
}

namespace {
struct AdapterPublisher {
  Clock::time_point next, heartbeat, next_watch;
  Json last;
  bool watching = false;
  // Every Reset request this session has run: an earlier request read again never runs twice.
  std::unordered_set<std::string> resets_run;

  void publish();
};

void AdapterPublisher::publish() {
  const auto now = Clock::now();
  if (now < next) return;
  if (now >= next_watch) {
    next_watch = now + std::chrono::milliseconds(kRuntimePollMs);
    const bool was_watching = watching;
    try {
      const auto watch = load(game_file(kWatchPrefix, process), 1024);
      watching = watch.is_object() && fresh(watch.at("updated").get<uint64_t>(), timestamp(), kFreshMs) &&
          host::settings_process_alive(watch.at("pid").get<unsigned long>());
    } catch (const Json::exception&) { watching = false; }
    if (watching && !was_watching) last = {};
  }
  next = watching ? std::min(now + std::chrono::milliseconds(kAdapterPollMs), next_watch) : next_watch;
  if (!watching) return;
  try {
    const auto request = load(game_file(kResetPrefix, process), 1024);
    if (request.is_object() && request.at("pid") == process && request.at("session") == session) {
      const auto id = request.at("id").get<std::string>();
      const bool current = fresh(request.at("issued").get<uint64_t>(), timestamp(), kResetExpiryMs);
      if (current && resets_run.insert(id).second) {
        if (host::gcadapter_request_reset()) host::log("gc adapter: reset requested by settings");
      }
    }
  } catch (const Json::exception&) {}
  unsigned mask;
  std::array<host::PadState, 4> pads;
  {
    std::lock_guard<std::mutex> lock(adapter_mutex);
    mask = adapter_mask;
    pads = adapter_pads;
  }
  Json values = Json::array();
  for (unsigned i = 0; i < 4; ++i) {
    const auto& p = pads[i];
    values.push_back({p.button, p.stick_x, p.stick_y, p.sub_x, p.sub_y, p.trig_l, p.trig_r, p.analog_a, p.analog_b, p.err});
  }
  Json data = {{"pid", process}, {"session", session}, {"mask", mask}, {"pads", std::move(values)},
               {"rate", host::gcadapter_poll_rate_hz()}, {"problem", host::gcadapter_problem()},
               {"resetting", host::gcadapter_reset_pending()}};
  if (mask) {
    data["scope"] = Json::array();
    data["raw"] = Json::array();
    for (int port = 0; port < 4; ++port) {
      Json samples = Json::array();
      Json hardware;
      if (mask & (1u << port)) {
        host::GCScopeSample batch[64];
        const int count = host::gcadapter_scope(port, batch, std::size(batch));
        for (int i = 0; i < count; ++i) {
          const auto& s = batch[i];
          samples.push_back({s.time_us, s.raw_ax, s.raw_ay, s.raw_cx, s.raw_cy, s.ax, s.ay, s.cx, s.cy,
                             s.raw_l, s.raw_r, s.l, s.r, s.raw_buttons, s.buttons, s.hw_ax, s.hw_ay, s.hw_cx, s.hw_cy});
        }
        HardwareInput r;
        if (host::gcadapter_phob_raw(port, r))
          hardware = {r.buttons, r.ax, r.ay, r.cx, r.cy, r.ax0, r.ay0, r.cx0, r.cy0, r.la, r.ra};
      }
      data["scope"].push_back(std::move(samples));
      data["raw"].push_back(std::move(hardware));
    }
  }
  if (data == last && now < heartbeat) return;
  auto snapshot = data;
  snapshot["updated"] = timestamp();
  if (store(game_file(kAdapterPrefix, process), snapshot)) { last = std::move(data); heartbeat = now + std::chrono::milliseconds(kRuntimePollMs); }
}

// At normal priority: below it, other busy programs starved it (the window lost readings and Reset).
void run_worker() {
  AdapterPublisher adapter;
  Json last_graphics;
  while (!worker_stopping) {
    const bool adapter_enabled = !folder.empty() && !host::options.no_gc_adapter;
    std::optional<Graphics> graphics;
    {
      std::unique_lock<std::mutex> lock(worker_mutex);
      const auto ready = [] { return worker_stopping.load() || pending_graphics.has_value(); };
      if (adapter_enabled) worker_wake.wait_until(lock, adapter.next, ready);
      else worker_wake.wait(lock, ready);
      graphics.swap(pending_graphics);
    }
    if (worker_stopping) break;
    if (!worker_stopping && graphics) write_graphics(*graphics, last_graphics);
    if (!worker_stopping && adapter_enabled) adapter.publish();
  }
}
}  // namespace

double adapter_rate() {
  if (!use_remote_adapter) return host::gcadapter_poll_rate_hz();
  return adapter_stale ? 0.0 : poll_rate;
}
bool adapter_readings_stale() { return adapter_stale || game_gone; }
std::string adapter_problem() {
  if (!use_remote_adapter) return host::gcadapter_problem();
  return adapter_stale ? std::string() : problem;
}
bool adapter_reset_pending() {
  if (!use_remote_adapter) return host::gcadapter_reset_pending();
  return !adapter_stale && resetting;
}
bool reset_adapter() {
  if (!use_remote_adapter) return host::gcadapter_request_reset();
  if (adapter_stale || !source_pid) return false;
  // A new ID per press: the game runs each one once, and none after kResetExpiryMs.
  const auto id = std::to_string(process) + "-" + std::to_string(session) + "-" + std::to_string(++reset_sequence);
  return store(game_file(kResetPrefix, source_pid),
               {{"pid", source_pid}, {"session", source_session}, {"id", id}, {"issued", timestamp()}});
}

int adapter_scope(int port, host::GCScopeSample* out, int max) {
  if (!use_remote_adapter) return host::gcadapter_scope(port, out, max);
  if (adapter_stale || port < 0 || port >= 4 || max <= 0) return 0;
  const auto& samples = scopes[port];
  const int count = static_cast<int>(std::min(samples.size(), static_cast<size_t>(max)));
  std::copy(samples.end() - count, samples.end(), out);
  return count;
}

bool adapter_raw(int port, HardwareInput& in) {
  if (!use_remote_adapter) return host::gcadapter_phob_raw(port, in);
  if (adapter_stale || port < 0 || port >= 4 || !raw[port]) return false;
  in = *raw[port];
  return true;
}
}  // namespace gx::settings_runtime
