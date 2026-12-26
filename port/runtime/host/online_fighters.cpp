// Custom fighters online: see online_fighters.h and docs/online-custom-content.md.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "online_fighters.h"

#include "fighter_package.h"
#include "host_events.h"
#include "host_log.h"
#include <filesystem>
#include <functional>
#include <string>
#include <vector>
#include "http_client.h"
#include "release_scope.h"
#include "roster.h"
#include "test_env.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace host::online_fighters {
namespace {

namespace fs = std::filesystem;

constexpr size_t kRosterMax = cw::kMaxFighters;
using Clock = std::chrono::steady_clock;
constexpr auto kRetryDelay = std::chrono::seconds(3);

// One roster fighter, as last published.
struct Entry {
  fs::path path;
  std::string name;                                     // the player's words: printable, at most 24 letters
  std::vector<uint8_t> record;
  std::vector<roster::File> files;
  std::string why_not;                                  // "" when it may be offered online
  std::string read_problem;
  Clock::time_point retry_at{};
  uint64_t serial = 0;
  bool hashing = false;
  bool hashed = false;
  cw::Sha256 content{};
};

// What one peer said and is.
struct PeerState {
  bool have_set = false;
  std::vector<cw::HaveEntry> have;
};

std::mutex g_mutex;
bool g_usable = false;
std::vector<Entry> g_roster;
uint32_t g_generation = 1;                             // have_generation()
uint64_t g_lobby_generation = 0;
bool g_retry_requested = false;
Clock::time_point (*g_retry_clock)() = Clock::now;
std::function<void()> g_before_retry;
std::condition_variable g_retry_idle;
bool g_retry_active = false;

Clock::time_point retry_now() {
  return g_retry_clock();
}
using FileHashes = std::map<std::string, std::string>;
std::mutex g_file_sha_mutex;                           // held only while accessing the cache
FileHashes g_file_sha;                                // "path|size|time" -> hex
PeerState g_peer[4];
std::vector<Peer> g_session;                           // update_session's list
uint64_t g_connected_ms = 0;                           // and how long ago the connection was made
constexpr uint64_t kBuildWaitMs = 3000, kListWaitMs = 10000;
std::string g_line;
bool g_spinner = false;
using MatchFiles = std::map<fs::path, std::string>;
struct Match {
  bool reserved = false;
  uint64_t setup = 0;
  std::array<uint8_t, 4> ids{};
  std::array<cw::Sha256, 4> content{};
  MatchFiles files;
  std::map<uint8_t, std::string> fighters;
};
Match g_match;
// Any unpinned read can still be resident in the game's preload cache at lock-in.
using Slice = std::pair<uint32_t, uint32_t>;  // offset and length inside the file
std::map<fs::path, std::map<Slice, std::string>> g_preloads;

// MELEE_TEST_NO_CUSTOM_FIGHTERS=1: a Nucleus from before custom fighters online, for tests. And the
// same whenever this release has no Fighters (release_scope.h): no capability bit, no list, nothing
// offered, so two such clients play as Nucleus did before custom fighters online.
bool test_off() {
  static const bool off = [] {
    const char* v = host::test_env::getenv("MELEE_TEST_NO_CUSTOM_FIGHTERS");
    return v && v[0] == '1';
  }();
  return off || !host::release_scope::on(host::release_scope::kFighters);
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
  return s;
}

// The fighter's name as the select screen's line can draw it.
std::string display_name(const std::string& name) {
  std::string out;
  for (const char c : name) {
    if (out.size() >= 24) break;
    if (std::isalnum((unsigned char)c) || c == ' ' || c == '.' || c == '-' || c == '\'') out += c;
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out.empty() ? std::string("This fighter") : out;
}

std::string short_hex(const cw::Sha256& h) { return cw::hex(h).substr(0, 16); }

bool from_hex(const std::string& text, cw::Sha256* out) {
  if (text.size() != 64) return false;
  for (size_t i = 0; i < 32; ++i) {
    uint8_t v = 0;
    for (int k = 0; k < 2; ++k) {
      const char c = (char)std::tolower((unsigned char)text[i * 2 + k]);
      const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
      if (d < 0) return false;
      v = (uint8_t)(v << 4 | d);
    }
    (*out)[i] = v;
  }
  return true;
}

// The SHA-256 of a file, kept while its size and time stay.
bool file_sha(const roster::File& file, std::string* hex, std::string* why, FileHashes& new_hashes,
              MatchFiles* pinned) {
  const auto& path = file.path;
  const auto unreadable = [&] {
    *why = "cannot read " + path.filename().u8string();
    return false;
  };
  std::error_code ec;
  const uint64_t size = fs::file_size(path, ec);
  if (ec || size != file.size || size > std::string().max_size() ||
      size > static_cast<uint64_t>(std::numeric_limits<std::streamsize>::max())) return unreadable();
  const auto time = fs::last_write_time(path, ec).time_since_epoch().count();
  if (ec) return unreadable();
  const std::string key = path.u8string() + "|" + std::to_string(size) + "|" + std::to_string((long long)time);
  if (!pinned) {
    std::lock_guard<std::mutex> lock(g_file_sha_mutex);
    if (const auto it = g_file_sha.find(key); it != g_file_sha.end()) { *hex = it->second; return true; }
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) return unreadable();
  std::string bytes(static_cast<size_t>(size), '\0');
  if (size && !in.read(bytes.data(), static_cast<std::streamsize>(size))) return unreadable();
  if (fs::file_size(path, ec) != size || ec ||
      fs::last_write_time(path, ec).time_since_epoch().count() != time || ec) return unreadable();
  *hex = host::http::sha256_hex(bytes.data(), bytes.size());
  if (hex->empty()) return unreadable();
  if (pinned) pinned->emplace(path, std::move(bytes));
  else new_hashes.emplace(key, *hex);
  return true;
}

bool content_hash(const Entry& e, cw::Sha256* out, std::string* why, FileHashes& new_hashes,
                  MatchFiles* pinned) {
  std::string buf = "nucleus-fighter-3";
  buf.push_back('\0');
  const auto put32 = [&buf](uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) buf.push_back((char)(uint8_t)(v >> s));
  };
  put32((uint32_t)e.record.size());
  buf.append((const char*)e.record.data(), e.record.size());
  put32((uint32_t)e.files.size());
  for (const auto& file : e.files) {
    std::string hex;
    if (!file_sha(file, &hex, why, new_hashes, pinned)) return false;
    buf += file.name;
    buf.push_back('\0');
    buf += lower(hex);
  }
  return from_hex(host::http::sha256_hex(buf.data(), buf.size()), out);
}

struct HashResult {
  cw::Sha256 hash{};
  std::string why;
  FileHashes new_hashes;
};

HashResult verify(const Entry& e, MatchFiles* pinned = nullptr) {
  HashResult result;
  try {
    if (host::test_env::automated_getenv("MELEE_TEST_FIGHTER_HASH_ATTEMPTS"))
      host::log("online fighters: reading %s for content hash", e.name.c_str());
    if (content_hash(e, &result.hash, &result.why, result.new_hashes, pinned)) return result;
  } catch (...) {}
  if (result.why.empty()) result.why = "cannot hash its files";
  return result;
}

// Caller holds g_mutex. Cache and publish only after checking that the work still belongs here.
bool publish_hash(Entry& e, HashResult result) {
  {
    std::lock_guard<std::mutex> lock(g_file_sha_mutex);
    g_file_sha.merge(result.new_hashes);
  }
  if (result.why.empty()) {
    e.hashed = true;
    e.content = result.hash;
    e.read_problem.clear();
    host::log("online fighters: %s is content %s", e.name.c_str(), short_hex(e.content).c_str());
    return true;
  }
  e.retry_at = retry_now() + kRetryDelay;
  if (e.read_problem == result.why) return false;
  e.read_problem = std::move(result.why);
  host::log("online fighters: %s is not offered online: %s", e.name.c_str(), e.read_problem.c_str());
  return true;
}

bool retry_due(const Entry& e, Clock::time_point now) {
  return !e.read_problem.empty() && !e.hashing && e.why_not.empty() && now >= e.retry_at;
}

struct HashWorker {
  std::condition_variable wake;
  bool stopping = false;
  std::thread thread;

  HashWorker() : thread([this] { run(); }) {}
  ~HashWorker() {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      stopping = true;
    }
    wake.notify_one();
    thread.join();
  }

  void run() {
    std::unique_lock<std::mutex> lock(g_mutex);
    for (;;) {
      wake.wait(lock, [&] { return stopping || g_retry_requested; });
      if (stopping) return;
      const auto now = retry_now();
      const auto next = std::find_if(g_roster.begin(), g_roster.end(), [now](const Entry& e) { return retry_due(e, now); });
      if (!g_usable || next == g_roster.end()) {
        g_retry_requested = false;
        g_retry_idle.notify_all();
        continue;
      }
      const Entry work = *next;
      const auto lobby = g_lobby_generation;
      next->hashing = true;
      next->retry_at = now + kRetryDelay;
      g_retry_active = true;
      auto before_retry = g_before_retry;
      lock.unlock();
      if (before_retry) before_retry();
      auto result = verify(work);
      lock.lock();
      g_retry_active = false;
      g_retry_idle.notify_all();
      if (stopping) return;
      if (lobby != g_lobby_generation) continue;
      const auto current = std::find_if(g_roster.begin(), g_roster.end(),
                                        [&](const Entry& e) { return e.serial == work.serial; });
      if (current == g_roster.end()) continue;
      current->hashing = false;
      if (publish_hash(*current, std::move(result))) ++g_generation;
    }
  }
};

// Caller holds g_mutex. The first check completes before the select poll sends the list.
void prepare_locked() {
  if (!g_usable) return;
  bool changed = false;
  for (auto& e : g_roster)
    if (!e.hashed && e.why_not.empty() && e.read_problem.empty())
      changed |= publish_hash(e, verify(e));
  if (changed) ++g_generation;

  const auto now = retry_now();
  if (std::none_of(g_roster.begin(), g_roster.end(), [now](const Entry& e) { return retry_due(e, now); })) return;
  static HashWorker worker;
  g_retry_requested = true;
  worker.wake.notify_one();
}

bool eligible_locked(size_t k) {
  return g_usable && k < g_roster.size() && k < kRosterMax && g_roster[k].why_not.empty();
}

bool offered_locked(size_t k) {
  return eligible_locked(k) && g_roster[k].hashed;
}

std::string player(uint8_t port) { return "P" + std::to_string(port + 1); }

// Caller holds g_mutex. The verdict on roster fighter k with the session as it is.
Verdict verdict_locked(size_t k, std::string* why) {
  const auto say = [why](const std::string& s) { if (why) *why = s; };
  if (!eligible_locked(k)) { say("This fighter can't be played online."); return kRefused; }
  const Entry& e = g_roster[k];
  if (!e.read_problem.empty()) { say(e.name + "'s files could not be read."); return kRefused; }
  if (g_session.empty()) return kSelectable;
  if (!e.hashed) { say("Checking " + e.name + "'s files."); return kPending; }
  Verdict worst = kSelectable;
  std::string pending;
  for (const Peer& p : g_session) {
    if (!p.build_known && g_connected_ms < kBuildWaitMs) { worst = kPending; pending = "Checking " + player(p.port) + "'s fighters."; continue; }
    if (!p.takes) { say(player(p.port) + "'s game cannot use added fighters."); return kRefused; }
    const PeerState& s = g_peer[p.port & 3];
    if (!s.have_set) {
      if (g_connected_ms >= kListWaitMs) { say(player(p.port) + "'s game cannot use added fighters."); return kRefused; }
      worst = kPending;
      pending = "Checking " + player(p.port) + "'s fighters.";
      continue;
    }
    const bool has = std::any_of(s.have.begin(), s.have.end(), [&](const cw::HaveEntry& h) { return h.content == e.content; });
    if (!has) { say(player(p.port) + " needs the same fighter."); return kRefused; }
  }
  if (worst == kPending) say(pending);
  return worst;
}

}  // namespace

bool enabled() { return !test_off(); }

void roster_published(bool usable, const std::function<bool(const std::string&, const fs::path&, uint64_t)>& served) {
  const auto& list = host::roster::fighters();
  usable = usable && !test_off();
  std::vector<Entry> next;
  std::set<std::string> earlier;
  for (size_t k = 0; k < list.size(); ++k) {
    const auto& f = list[k];
    Entry e;
    e.path = f.path;
    e.name = display_name(f.name);
    e.record = f.record;
    e.files = f.files;
    for (auto& file : e.files) file.name = lower(file.name);
    std::sort(e.files.begin(), e.files.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    std::string clash;
    for (const auto& file : e.files)
      if ((!earlier.insert(file.name).second || (served && !served(file.name, file.path, file.size))) && clash.empty())
        clash = "its file " + file.name + " cannot be served from this fighter's folder";
    // A fighter with code of its own (a .mufighter plugin, as Wolf and Shulk) waits for plugin trust:
    // what its fighter.json gives the game that is not the game's own, or code beside its files.
    std::string code;
    {
      const std::string text = host::roster::manifest_text(f.path);
      int donor = -1;
      code = host::fighter_package::needs_plugin(host::fighter_package::manifest_facts(text, &donor));
      std::error_code ec;
      if (fs::is_directory(f.path / "code", ec)) code = "a code folder";
      for (fs::directory_iterator it(f.path, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string ext = lower(it->path().extension().u8string());
        if (ext == ".mufighter" || ext == ".c" || ext == ".h") code = "code beside its files";
      }
    }
    e.why_not = k >= kRosterMax ? "past the roster's 32 fighters"
              : !clash.empty() ? clash
              : !code.empty() ? "it brings code of its own (" + code + ")"
              : "";
    next.push_back(std::move(e));
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  static uint64_t serial = 0;
  for (Entry& e : next) {
    e.serial = ++serial;
    const bool said = std::any_of(g_roster.begin(), g_roster.end(), [&](const Entry& o) { return o.path == e.path && o.why_not == e.why_not; });
    if (!e.why_not.empty() && usable && !said)
      host::log("online fighters: %s is not offered online: %s", e.name.c_str(), e.why_not.c_str());
    // The hash carries over while the record and files are the same.
    for (const auto& old : g_roster)
      if (old.path == e.path && old.record == e.record && old.files == e.files && old.why_not == e.why_not) {
        e.serial = old.serial;
        e.hashed = old.hashed;
        e.hashing = old.hashing;
        e.content = old.content;
        e.read_problem = old.read_problem;
        e.retry_at = old.retry_at;
      }
  }
  // The game asks again at every screen that shows the roster: the list changes only with the set.
  bool same = g_roster.size() == next.size() && usable == g_usable;
  for (size_t k = 0; same && k < next.size(); ++k)
    same = g_roster[k].path == next[k].path && g_roster[k].record == next[k].record && g_roster[k].files == next[k].files &&
           g_roster[k].why_not == next[k].why_not && g_roster[k].hashed == next[k].hashed;
  g_usable = usable;
  if (!same) {
    g_roster = std::move(next);
    ++g_generation;
  }
}

bool roster_usable() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_usable;
}

bool is_custom(uint8_t id) {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_usable && id >= cw::kFirstId && (size_t)(id - cw::kFirstId) < g_roster.size();
}

uint32_t offered_online() {
  std::lock_guard<std::mutex> lock(g_mutex);
  uint32_t bits = 0;
  for (size_t k = 0; k < g_roster.size() && k < kRosterMax; ++k)
    if (eligible_locked(k) && g_roster[k].read_problem.empty()) bits |= 1u << k;
  return bits;
}

uint32_t installed_mask() {
  std::lock_guard<std::mutex> lock(g_mutex);
  uint32_t bits = 0;
  for (size_t k = 0; k < g_roster.size() && k < kRosterMax; ++k) bits |= 1u << k;
  return bits;
}

void prepare() {
  std::lock_guard<std::mutex> lock(g_mutex);
  prepare_locked();
}

void testing::set_retry_clock(Clock::time_point (*now)()) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_retry_clock = now ? now : Clock::now;
}

void testing::before_retry(std::function<void()> hook) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_before_retry = std::move(hook);
}

bool testing::wait_for_idle(std::chrono::milliseconds timeout) {
  std::unique_lock<std::mutex> lock(g_mutex);
  return g_retry_idle.wait_for(lock, timeout, [] { return !g_retry_requested && !g_retry_active; });
}

bool local_have(cw::Have* out) {
  std::lock_guard<std::mutex> lock(g_mutex);
  out->entries.clear();
  for (size_t k = 0; k < g_roster.size() && k < kRosterMax; ++k) {
    if (!eligible_locked(k) || !g_roster[k].read_problem.empty()) continue;
    if (!offered_locked(k)) { out->entries.clear(); return false; }
    out->entries.push_back({(uint8_t)(cw::kFirstId + k), g_roster[k].content});
  }
  return true;
}

uint32_t have_generation() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_generation;
}

void peer_have(const cw::Have& have) {
  if (have.sender_port > 3) return;
  std::lock_guard<std::mutex> lock(g_mutex);
  PeerState& s = g_peer[have.sender_port];
  if (s.have_set && s.have == have.entries) return;
  s.have_set = true;
  s.have = have.entries;
  std::string list;
  for (const auto& h : have.entries) list += (list.empty() ? "" : ", ") + std::to_string(h.id) + " " + short_hex(h.content);
  host::log("online fighters: %s has %zu added fighter(s)%s%s", player(have.sender_port).c_str(), have.entries.size(),
            list.empty() ? "" : ": ", list.c_str());
}

bool peer_list_known(uint8_t port) {
  std::lock_guard<std::mutex> lock(g_mutex);
  return port < 4 && g_peer[port].have_set;
}

void update_session(const std::vector<Peer>& peers, uint64_t connected_ms) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!peers.empty()) prepare_locked();
  g_session = peers;
  g_connected_ms = connected_ms;
}

void reset() {
  std::lock_guard<std::mutex> lock(g_mutex);
  ++g_lobby_generation;
  g_retry_requested = false;
  for (auto& e : g_roster) e.hashing = false;
  for (auto& p : g_peer) p = PeerState{};
  g_session.clear();
  g_connected_ms = 0;
  g_line.clear();
  g_spinner = false;
  g_match = {};
}

Verdict verdict(uint8_t id, std::string* why) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (id < cw::kFirstId) return kSelectable;
  return verdict_locked((size_t)(id - cw::kFirstId), why);
}

uint32_t selectable_mask() {
  std::lock_guard<std::mutex> lock(g_mutex);
  uint32_t bits = 0;
  for (size_t k = 0; k < g_roster.size() && k < kRosterMax; ++k)
    if (verdict_locked(k, nullptr) == kSelectable) bits |= 1u << k;
  return bits;
}

std::string reason(int k) {
  std::lock_guard<std::mutex> lock(g_mutex);
  std::string why;
  if (k < 0 || verdict_locked((size_t)k, &why) == kSelectable) return "";
  return why;
}

bool every_peer_has(uint8_t id, const std::vector<uint8_t>& ports) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (ports.empty() || id < cw::kFirstId) return false;
  const size_t k = (size_t)(id - cw::kFirstId);
  if (!offered_locked(k)) return false;
  for (uint8_t port : ports) {
    if (port > 3 || !g_peer[port].have_set) return false;
    const auto& have = g_peer[port].have;
    if (std::none_of(have.begin(), have.end(), [&](const cw::HaveEntry& h) { return h.content == g_roster[k].content; }))
      return false;
  }
  return true;
}

bool map_remote(uint8_t port, uint8_t sent_id, uint8_t* local_id, cw::Sha256* content) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (port > 3 || !g_usable || !g_peer[port].have_set) return false;
  const auto& have = g_peer[port].have;
  const auto it = std::find_if(have.begin(), have.end(), [sent_id](const cw::HaveEntry& h) { return h.id == sent_id; });
  if (it == have.end()) return false;
  for (size_t k = 0; k < g_roster.size() && k < kRosterMax; ++k)
    if (offered_locked(k) && g_roster[k].content == it->content) {
      *local_id = (uint8_t)(cw::kFirstId + k);
      if (content) *content = it->content;
      return true;
    }
  return false;
}

bool content_of(uint8_t local_id, cw::Sha256* out) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (local_id < cw::kFirstId) return false;
  const size_t k = (size_t)(local_id - cw::kFirstId);
  if (!eligible_locked(k)) return false;
  prepare_locked();
  if (!offered_locked(k)) return false;
  *out = g_roster[k].content;
  return true;
}

bool reserve_match(uint64_t setup, const std::array<uint8_t, 4>& ids, const std::array<cw::Sha256, 4>& content) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_match.reserved && g_match.setup == setup && g_match.ids == ids && g_match.content == content) return true;
  g_match = {};
  Match match{true, setup, ids, content, {}, {}};
  std::set<uint8_t> verified;
  for (uint8_t port = 0; port < ids.size(); ++port) {
    if (content[port] == cw::Sha256{}) continue;
    if (ids[port] < cw::kFirstId) return false;
    const auto k = ids[port] - cw::kFirstId;
    if (!offered_locked(k) || g_roster[k].content != content[port]) return false;
    auto& e = g_roster[k];
    if (verified.insert(ids[port]).second) {
      auto current = verify(e, &match.files);
      if (!current.why.empty() || current.hash != content[port]) {
        host::log("online fighters: %s changed or could not be read at lock-in", e.name.c_str());
        e.hashed = false;
        publish_hash(e, std::move(current));
        ++g_generation;
        return false;
      }
      for (const auto& file : e.files) {
        const auto preload = g_preloads.find(file.path);
        if (preload == g_preloads.end()) continue;
        const auto& bytes = match.files.at(file.path);
        for (const auto& [slice, digest] : preload->second) {
          const auto [at, size] = slice;
          if (at <= bytes.size() && size <= bytes.size() - at && !digest.empty() &&
              host::http::sha256_hex(bytes.data() + at, size) == digest) continue;
          host::log("online fighters: cached reads of %s differ from the verified file", file.name.c_str());
          return false;
        }
      }
    }
    match.fighters[port] = cw::hex(content[port]) + " " + e.name;
  }
  for (const auto& m : match.fighters)
    host::log("online fighters: pinned P%u's %s for this match", m.first + 1u, m.second.c_str());
  g_match = std::move(match);
  return true;
}

void clear_match() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_match = {};
}

bool read_file(const fs::path& path, uint32_t length, uint32_t offset, void* dst, uint32_t size) {
  if (offset > length || size > length - offset) return false;
  if (size == 0) return true;
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto found = g_match.files.find(path);
  if (found != g_match.files.end()) {
    const auto& bytes = found->second;
    if (bytes.size() != length) return false;
    std::memcpy(dst, bytes.data() + offset, size);
  } else {
    std::ifstream in(path, std::ios::binary);
    in.seekg(offset);
    if (!in.read(static_cast<char*>(dst), size)) return false;
  }
  if (g_usable) {
    const auto digest = host::http::sha256_hex(dst, size);
    auto& reads = g_preloads[path];
    const auto [it, inserted] = reads.emplace(Slice{offset, size}, digest);
    // Both versions could still be cached. A later read cannot remove the old proof.
    if (!inserted && it->second != digest) it->second.clear();
  }
  return true;
}

std::map<uint8_t, std::string> match_fighters() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_match.fighters;
}

void set_line(const std::string& text, bool spinner) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (text != g_line) host::log("online fighters: select screen line \"%s\"", text.c_str());
  g_line = text;
  g_spinner = spinner;
}

std::string line(bool* spinner) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (spinner) *spinner = g_spinner;
  return g_line;
}

}  // namespace host::online_fighters
