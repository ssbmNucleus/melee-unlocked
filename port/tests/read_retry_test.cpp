// SPDX-License-Identifier: GPL-2.0-or-later
#include "host/host_diagnostics.h"
#include "host/host.h"
#include "host/online_fighters.h"
#include "host/release_scope.h"
#include "host/roster.h"
#include "host/test_env.h"
#include "hle/slippi_host.h"
#include "hle/slippi_hsd_links.h"
#include "hle/slippi_netplay_receive.h"
#include "mu_css_grid.h"
#include <windows.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <random>
#include <thread>
#include <vector>

namespace {
namespace fs = std::filesystem;
int failures = 0;
#define CHECK(condition) do { if (!(condition)) { std::printf("FAIL line %d: %s\n", __LINE__, #condition); ++failures; } } while (0)

void put32(std::vector<uint8_t>& bytes, size_t offset, uint32_t value) {
  for (int i = 0; i < 4; ++i) bytes[offset + i] = (uint8_t)(value >> (24 - 8 * i));
}

void disc_table_retry() {
  // The host keeps its disc open until exit. Use a per-process fixture in CTest's build folder.
  const auto root = fs::path("read-retry-disc-" + std::to_string(GetCurrentProcessId()));
  const auto image = root / "retail.iso";
  const auto sys = root / "Sys";
  const auto files = sys / "GameFiles" / "GALE01";
  fs::create_directories(files);
  host::options.sys_dir = sys.string();
  constexpr uint32_t table = 0x8000, member = 0x9000, sample_at = 0xa000;
  constexpr char name[] = "Retry.dat";
  constexpr char sample_name[] = "Sample.dat";
  constexpr char source[] = "hello world";
  namespace hsd = slippi::hsd;
  hsd::Archive archive;
  hsd::Extent root_extent, texture;
  root_extent.data.resize(16);
  root_extent.pointers = {{0, 1}};
  texture.data.assign(64, 7);
  archive.extents = {root_extent, texture};
  archive.roots = {{"sample_root", 0}};
  std::vector<uint8_t> retail, linked;
  hsd::Error error;
  CHECK(archive.serialize(&retail, &error));
  CHECK(hsd::link(archive, 1, "slp:Sample.dat:sample_root/0", &error));
  CHECK(archive.serialize(&linked, &error));
  CHECK(bool(std::ofstream(files / "Linked.dat", std::ios::binary).write((const char*)linked.data(), linked.size())));
  // Copy the eleven source bytes verbatim with VCDIFF.
  const uint8_t diff[] = {0xd6, 0xc3, 0xc4, 0, 0, 1, 11, 0, 8, 11, 0, 0, 2, 1, 19, 11, 0};
  CHECK(bool(std::ofstream(files / "Retry.dat.diff", std::ios::binary).write((const char*)diff, sizeof diff)));

  constexpr uint32_t table_size = 36 + sizeof name + sizeof sample_name;
  std::vector<uint8_t> bytes(sample_at + retail.size());
  std::memcpy(bytes.data(), "GALE01", 6);
  put32(bytes, 0x424, table);
  put32(bytes, 0x428, table_size);
  put32(bytes, table, 0x01000000);
  put32(bytes, table + 8, 3);
  put32(bytes, table + 16, member);
  put32(bytes, table + 20, sizeof source - 1);
  put32(bytes, table + 24, sizeof name);
  put32(bytes, table + 28, sample_at);
  put32(bytes, table + 32, (uint32_t)retail.size());
  std::memcpy(bytes.data() + table + 36, name, sizeof name);
  std::memcpy(bytes.data() + table + 36 + sizeof name, sample_name, sizeof sample_name);
  std::memcpy(bytes.data() + member, source, sizeof source - 1);
  std::memcpy(bytes.data() + sample_at, retail.data(), retail.size());
  CHECK(bool(std::ofstream(image, std::ios::binary).write((const char*)bytes.data(), bytes.size())));
  CHECK(host::disc_open(image.string()));

  HANDLE handle = CreateFileW(image.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
  OVERLAPPED range{};
  range.Offset = table;
  CHECK(handle != INVALID_HANDLE_VALUE &&
        LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, table_size, 0, &range));
  uint32_t offset = 0, size = 0;
  CHECK(host::disc_find_file(name, &offset, &size) == host::DiscFileResult::ReadFailed && offset == 0 && size == 0);
  CHECK(slippi::system_game_file("Linked.dat").empty());
  CHECK(slippi::system_game_file(name).empty());
  if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
  CHECK(host::disc_find_file("retry.dat", &offset, &size) == host::DiscFileResult::Found &&
        offset == member && size == sizeof source - 1);
  CHECK(host::disc_find_file("missing.dat", nullptr, nullptr) == host::DiscFileResult::Missing);
  const auto resolved = slippi::system_game_file("Linked.dat");
  std::string difference;
  CHECK(!resolved.empty() && hsd::same(retail, resolved, &difference));
  const auto patched = slippi::system_game_file(name);
  CHECK(std::string(patched.begin(), patched.end()) == source);
}

std::chrono::steady_clock::time_point retry_time;
std::chrono::steady_clock::time_point retry_clock() { return retry_time; }

void ranked_and_unranked_picks() {
  using namespace slippi;
  for (const auto mode : {Matchmaking::RANKED, Matchmaking::UNRANKED, Matchmaking::DIRECT, Matchmaking::TEAMS}) {
    for (const auto id : {uint8_t(25), uint8_t(26), uint8_t(57)}) {
      const uint8_t wire[] = {NP_MSG_SLIPPI_MATCH_SELECTIONS, id, 0, 1, 1, 0, 32, 1, 0, 0, 0, 1, 0, 0};
      Packet packet(wire, sizeof wire);
      uint8_t message = 0;
      packet >> message;
      CHECK(message == NP_MSG_SLIPPI_MATCH_SELECTIONS);
      PlayerSelections pick;
      const auto result = receive::SelectionMessage(packet, mode, pick);
      const bool refused = id >= 26 && (mode == Matchmaking::RANKED || mode == Matchmaking::UNRANKED);
      CHECK(result == (refused ? receive::SelectionMessageResult::FighterRefused : receive::SelectionMessageResult::Accepted));
      CHECK(pick.character_id == id && pick.is_character_selected && pick.player_idx == 1);
    }
  }
}

void fighter_agreement(const std::filesystem::path& member, const host::online_fighters::cw::Sha256& hash) {
  namespace fighters = host::online_fighters;
  constexpr uint8_t id = fighters::cw::kFirstId;
  const std::vector<uint8_t> seats{1, 2, 3};
  fighters::reset();
  fighters::update_session({{1, true, true}, {2, true, true}, {3, true, true}}, 0);
  for (const auto port : seats) fighters::peer_have({port, {{uint8_t(id + port), hash}}});
  const auto draw = [] {
    static std::mt19937 rng;
    rng.seed(103);
    int custom = 0;
    const auto selectable = fighters::selectable_mask();
    for (int i = 0; i < 2048; ++i) {
      const int icon = mu_css_grid_draw(26, selectable,
        [](int count) { return int(rng() % count); },
        [](int icon, unsigned mask) { return mu_css_grid_random_allows(icon == 25 ? 0 : -1, mask); });
      custom += icon == 25;
    }
    return custom;
  };
  CHECK(fighters::verdict(id, nullptr) == fighters::kSelectable);
  CHECK(fighters::every_peer_has(id, seats));
  CHECK(draw() > 0);
  for (const auto port : seats) {
    uint8_t local = 0;
    CHECK(fighters::map_remote(port, id + port, &local, nullptr) && local == id);
    fighters::peer_have({port, {}});
    CHECK(fighters::verdict(id, nullptr) == fighters::kRefused);
    CHECK(!fighters::every_peer_has(id, seats));
    CHECK(draw() == 0);
    fighters::peer_have({port, {{uint8_t(id + port), hash}}});
  }

  const auto time = fs::last_write_time(member);
  const auto flip = [&] {
    std::fstream file(member, std::ios::binary | std::ios::in | std::ios::out);
    file.seekg(-1, std::ios::end);
    const auto byte = file.get();
    file.seekp(-1, std::ios::end);
    file.put((char)(byte ^ 1));
    file.close();
    fs::last_write_time(member, time);
  };
  const std::array<uint8_t, 4> ids{id, 0, 0, 0};
  const std::array<fighters::cw::Sha256, 4> content{hash, {}, {}, {}};
  const auto size = uint32_t(fs::file_size(member));
  uint8_t loaded = 0xFF;
  const auto read_last_byte = [&] { return fighters::read_file(member, size, size - 1, &loaded, 1); };
  CHECK(read_last_byte() && loaded == 0);
  CHECK(fighters::reserve_match(1, ids, content));
  flip();
  CHECK(fighters::reserve_match(1, ids, content));
  CHECK(read_last_byte() && loaded == 0);
  CHECK(!fighters::reserve_match(2, ids, content));
  fighters::cw::Sha256 changed{};
  CHECK(fighters::content_of(id, &changed) && changed != hash);
  // Even when everyone agrees on the new file, this client has an old read in the
  // game's cache. That read must not be quietly reused with the new setup hash.
  const std::array<fighters::cw::Sha256, 4> changed_content{changed, {}, {}, {}};
  for (const auto port : seats) fighters::peer_have({port, {{uint8_t(id + port), changed}}});
  CHECK(fighters::every_peer_has(id, seats));
  CHECK(!fighters::reserve_match(3, ids, changed_content));
  flip();
  fighters::reset();
}

void fighter_hash_retry() {
  namespace fighters = host::online_fighters;
  const fs::path root = "read-retry-fighters-" + std::to_string(GetCurrentProcessId());
  const auto fighter = root / "fixture";
  fs::create_directories(fighter);
  std::ofstream(fighter / "fighter.json") <<
      R"({"name":"Fixture","files":{"fighterDataPath":"PlTt.dat","fighterDataSymbol":"ftData","animFile":"Anim.bin","animCount":1},"functions":{"onLoad":2148423596}})";
  std::vector<uint8_t> dat(0x87);
  put32(dat, 0, (uint32_t)dat.size()); put32(dat, 4, 0x50);
  put32(dat, 8, 2); put32(dat, 12, 1);
  put32(dat, 0x28, 0x10); put32(dat, 0x2c, 0x20);
  put32(dat, 0x70, 8); put32(dat, 0x74, 12);
  std::memcpy(dat.data() + 0x80, "ftData", 7);
  std::ofstream(fighter / "PlTt.dat", std::ios::binary).write((const char*)dat.data(), dat.size());
  std::ofstream(fighter / "Anim.bin", std::ios::binary).put('\0');
  const auto member = fighter / "Probe.dat";
  dat.resize(96 * 1024);
  put32(dat, 0, (uint32_t)dat.size());
  std::ofstream(member, std::ios::binary).write((const char*)dat.data(), dat.size());

  HANDLE handle = CreateFileW(member.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
  OVERLAPPED range{};
  // A readable prefix followed by a denied range, with the size and timestamp unchanged.
  range.Offset = 64 * 1024;
  CHECK(handle != INVALID_HANDLE_VALUE &&
        LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 16, 0, &range));
  host::roster::scan(root);
  CHECK(host::roster::fighters().empty());
  CHECK(UnlockFileEx(handle, 0, 16, 0, &range));
  CHECK(host::roster::scan(root) && host::roster::fighters().size() == 1);
  CHECK(LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 16, 0, &range));
  host::release_scope::set_setting(host::release_scope::kFighters, true);
  fighters::roster_published(true);
  using Clock = std::chrono::steady_clock;
  using namespace std::chrono_literals;
  fighters::testing::set_retry_clock(retry_clock);
  const auto advance = [](auto elapsed) {
    CHECK(fighters::testing::wait_for_idle(2s));
    retry_time += elapsed;
  };
  const auto run_retry = [] {
    fighters::prepare();
    CHECK(fighters::testing::wait_for_idle(2s));
  };
  run_retry();
  fighters::cw::Sha256 hash{};
  fighters::cw::Have have;
  std::string why;
  CHECK(fighters::verdict(fighters::cw::kFirstId, &why) == fighters::kRefused);
  CHECK(why.find("could not be read") != std::string::npos && fighters::offered_online() == 0);
  CHECK(!fighters::content_of(fighters::cw::kFirstId, &hash) && hash == fighters::cw::Sha256{});
  CHECK(fighters::local_have(&have) && have.entries.empty());
  const auto failed_generation = fighters::have_generation();
  // Exercise the same frame polls across one cooldown while the file stays unreadable.
  unsigned polls = 0;
  for (; polls * 16 < 3400; ++polls) {
    fighters::update_session({{1, true, true}}, 0);
    fighters::offered_online();
    advance(16ms);
  }
  CHECK(fighters::have_generation() == failed_generation);
  host::log_flush();
  std::ifstream log(host::options.log_file);
  int attempts = 0;
  for (std::string line; std::getline(log, line);)
    if (line.find("reading Fixture for content hash") != std::string::npos) ++attempts;
  if (host::test_env::automated_getenv("MELEE_TEST_FIGHTER_HASH_ATTEMPTS")) {
    CHECK(attempts >= 1 && attempts <= 2);
    std::printf("locked fighter: %u select-screen polls in 3.4 s, %d hash attempts\n", polls, attempts);
  }
  if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
  advance(3s);
  run_retry();
  CHECK(fighters::content_of(fighters::cw::kFirstId, &hash) && hash != fighters::cw::Sha256{});
  CHECK(fighters::have_generation() != failed_generation && fighters::local_have(&have) &&
        have.entries.size() == 1 && have.entries[0].content == hash);
  have.sender_port = 1;
  fighters::peer_have(have);
  uint8_t mapped = 0;
  CHECK(fighters::every_peer_has(fighters::cw::kFirstId, {1}) &&
        fighters::map_remote(1, fighters::cw::kFirstId, &mapped, nullptr) && mapped == fighters::cw::kFirstId);

  // Moving the package changes the cache keys, so this is a fresh read of the same bytes.
  const auto fresh = root / "fresh";
  fs::rename(fighter, fresh);
  host::roster::scan(root);
  fighters::reset();
  fighters::roster_published(true);
  CHECK(fighters::offered_online() == 1 && fighters::selectable_mask() == 1);
  fighters::peer_have(have);
  fighters::update_session({{1, true, true}}, 0);
  fighters::cw::Have first_have;
  CHECK(fighters::selectable_mask() == 1 && fighters::local_have(&first_have) &&
        first_have.entries == have.entries);
  std::printf("readable fighter hash: %s\n", fighters::cw::hex(hash).c_str());
  fighters::cw::Sha256 fresh_hash{};
  CHECK(fighters::content_of(fighters::cw::kFirstId, &fresh_hash) && fresh_hash == hash);

  const auto reset_probe = root / "reset";
  fs::rename(fresh, reset_probe);
  host::roster::scan(root);
  const auto reset_member = reset_probe / member.filename();
  const HANDLE locked = CreateFileW(reset_member.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  CHECK(locked != INVALID_HANDLE_VALUE);
  fighters::roster_published(true);
  fighters::update_session({{1, true, true}}, 0);
  CHECK(fighters::verdict(fighters::cw::kFirstId, &why) == fighters::kRefused);
  if (locked != INVALID_HANDLE_VALUE) CloseHandle(locked);

  // Hold the worker after it takes the retry, then reset before it can publish.
  auto entered = std::make_shared<std::promise<void>>();
  std::promise<void> resume;
  auto entered_future = entered->get_future();
  auto resume_future = resume.get_future().share();
  fighters::testing::before_retry([entered, resume_future] {
    entered->set_value();
    resume_future.wait();
  });
  advance(3s);
  fighters::update_session({{1, true, true}}, 0);
  CHECK(entered_future.wait_for(2s) == std::future_status::ready);
  fighters::reset();
  const auto reset_generation = fighters::have_generation();
  resume.set_value();
  CHECK(fighters::testing::wait_for_idle(2s));
  fighters::testing::before_retry({});
  fighters::cw::Have after_reset;
  CHECK(fighters::have_generation() == reset_generation &&
        fighters::local_have(&after_reset) && after_reset.entries.empty());
  CHECK(!fighters::peer_list_known(1));
  advance(3s);
  fighters::update_session({{1, true, true}}, 0);
  CHECK(fighters::testing::wait_for_idle(2s));
  fighters::cw::Sha256 next_hash{};
  CHECK(fighters::content_of(fighters::cw::kFirstId, &next_hash) && next_hash == hash);
  fighters::testing::set_retry_clock(nullptr);
  fighter_agreement(reset_member, next_hash);
  fs::remove(reset_member);
  fs::remove(reset_probe / "Anim.bin");
  fs::remove(reset_probe / "PlTt.dat");
  fs::remove(reset_probe / "fighter.json");
  fs::remove(reset_probe);
  fs::remove(root);
}
}  // namespace

int main() {
  host::test_env::automated = true;
  _putenv_s("MELEE_TEST_FIGHTER_HASH_ATTEMPTS", "1");
  host::options.log_file = "t22-read-retry-" + std::to_string(GetCurrentProcessId()) + ".log";
  disc_table_retry();
  fighter_hash_retry();
  ranked_and_unranked_picks();
  if (failures == 0) std::puts("read retry tests passed");
  return failures == 0 ? 0 : 1;
}
