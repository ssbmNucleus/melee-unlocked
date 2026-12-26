// SPDX-License-Identifier: GPL-2.0-or-later
#include "source_host_internal.h"
#if MU_EXTRA_MOD_CATEGORY
#include "../mods/menu_archives.h"
#endif

#include <atomic>
#include <future>

namespace sh = source_port::host_internal;
#if MU_EXTRA_MOD_CATEGORY
namespace mm = host::menu_mods;
#endif
namespace fs = std::filesystem;

namespace {
constexpr char kCss[] = "MnSlChr.usd";
constexpr char kPath[] = "/mnslchr.usd";
constexpr uint32_t kDisc = 0x10000, kAudio = 0x30000;
std::vector<uint8_t> disc;
host::DiscFileResult find_result = host::DiscFileResult::Found;
bool unreadable;

void put32(std::vector<uint8_t>& data, size_t at, uint32_t value) {
  for (unsigned i = 0; i != 4; ++i) data[at + i] = static_cast<uint8_t>(value >> (24 - i * 8));
}

std::vector<uint8_t> archive(uint8_t marker, size_t size = 128) {
  std::vector<uint8_t> data(size);
  put32(data, 0, static_cast<uint32_t>(size));
  put32(data, 4, 32);
  put32(data, 12, 1);
  data[32] = marker;
  std::memcpy(data.data() + 72, "MnSelectChrDataTable", sizeof("MnSelectChrDataTable"));
  return data;
}

void require(bool passed, const char* description) {
  if (!passed) {
    std::fprintf(stderr, "FAIL: %s\n", description);
    std::exit(1);
  }
}

void check_copy(uint32_t start, const std::vector<uint8_t>& expected) {
  std::vector<uint8_t> bytes(expected.size());
  int32_t result = -2;
  sh::h_disc_read(start, bytes.data(), static_cast<uint32_t>(bytes.size()),
                 [](int32_t n, void* user) { *static_cast<int32_t*>(user) = n; }, &result);
  require(result == expected.size() && bytes == expected, "disc dispatch copies bytes and completes the queued read");
}
}  // namespace

namespace host {
DiscFileResult fixture_disc_find_file(const std::string& name, uint32_t* offset, uint32_t* size) {
  if (name != kCss) return DiscFileResult::Missing;
  *offset = kDisc;
  *size = static_cast<uint32_t>(disc.size());
  return find_result;
}

bool fixture_disc_read(uint32_t offset, void* dst, uint32_t size) {
  if (offset == kAudio) {
    std::memset(dst, 0xAB, size);
    return true;
  }
  if (offset != kDisc || unreadable || size != disc.size()) return false;
  std::memcpy(dst, disc.data(), size);
  return true;
}
}  // namespace host

namespace source_port::host_internal {
std::unordered_map<std::string, int32_t> g_paths{{kPath, 1}, {"/audio/fixture.hps", 3}};
}

#define MU_TEST_SOURCE_DISC
#include "test_fixtures.h"
#undef MU_TEST_SOURCE_DISC

namespace {
struct FixtureProvider {
  std::vector<uint8_t> pending;
  std::vector<uint32_t> events;

  static void refresh(void* ctx, uint32_t event, uint32_t flags, const char* path) {
    auto& self = *static_cast<FixtureProvider*>(ctx);
    self.events.push_back(event);
    if (event != MU_CONTENT_BEFORE_OPEN) {
      require(!path, "only before-open carries a path");
      if (event == MU_CONTENT_BOOT)
        require(flags == (MU_CONTENT_VANILLA_GAME | MU_CONTENT_ONLINE_TEST), "provider receives launch flags");
      return;
    }
    require(path && std::string(path) == "/fixture.dat", "provider receives the normalized path");
    if (self.pending.empty()) return;
    const auto* svc = mu_content_services();
    require(svc->set_override(svc->ctx, path, self.pending.data(), static_cast<uint32_t>(self.pending.size())) ==
        MU_CONTENT_OK, "before-open can publish a file");
    self.pending.assign(self.pending.size(), 0);
    self.pending.clear();
  }
};

void scope(uint8_t operation, const char* path = "Fixture.dat") {
  const auto* bytes = reinterpret_cast<const uint8_t*>(path);
  std::vector<uint8_t> payload{operation};
  payload.insert(payload.end(), bytes, bytes + std::strlen(path));
  uint32_t reply = 4096;
  require(sh::named_archive_scope_command(payload.data(), static_cast<uint32_t>(payload.size()), &reply) == 0 &&
          reply == 0, "archive scope command succeeds with an empty reply");
}

struct OpenedFile {
  int32_t entry;
  uint32_t start = 0, length = 0;
};

void match_content_test() {
  constexpr char path[] = "Fixture.dat";
  disc = archive(1);
  sh::g_paths["/fixture.dat"] = 1;
  sh::g_fst = {{0, 0, true}, {kDisc, static_cast<uint32_t>(disc.size()), false}};
  MuMatchContentRequest request{MU_MATCH_PEER, 0, 2, 8, {8, {}, "Fixture Stage"}};
  require(mu_content_prepare_match(1, &request) == MU_CONTENT_MISSING, "null provider cannot reserve a stage");

  struct Fixture {
    std::vector<uint8_t> bytes;
    int releases = 0;
    uint8_t digest[32] = {};
  } fixture{std::vector<uint8_t>(sh::kMatchContentSlot, 0x43)};
  auto hash = [&] {
    const auto hex = host::http::sha256_hex(fixture.bytes.data(), fixture.bytes.size());
    for (size_t i = 0; i < sizeof fixture.digest; ++i) {
      fixture.digest[i] = static_cast<uint8_t>(std::stoi(hex.substr(2 * i, 2), nullptr, 16));
    }
    std::memcpy(request.required_stage.sha256, fixture.digest, sizeof fixture.digest);
  };
  hash();
  MuMatchContentProvider provider{};
  provider.ctx = &fixture;
  provider.enabled = [](void*, uint32_t, uint32_t, int32_t) -> int32_t { return 1; };
  provider.prepare = [](void* ctx, const MuMatchContentRequest*, MuMatchStage* out) -> int32_t {
    auto& f = *static_cast<Fixture*>(ctx);
    *out = {{8, {}, "Fixture Stage"}, {8, "Fixture.dat"}, f.bytes.data(),
            static_cast<uint32_t>(f.bytes.size()), &f,
            [](void* lease) { ++static_cast<Fixture*>(lease)->releases; }};
    std::memcpy(out->identity.sha256, f.digest, sizeof f.digest);
    return MU_CONTENT_OK;
  };
  mu_content_bind_match(&provider);
  uint32_t changed = 0;
  require(mu_content_prepare_match(1, &request) == MU_CONTENT_OK && fixture.releases == 1 &&
          mu_content_prepare_match(1, &request) == MU_CONTENT_OK && fixture.releases == 1,
          "prepare copies the bytes, releases the input, and keeps the same reservation on retry");
  require(sh::h_disc_entrynum(path) == 1 && mu_content_match_stage(nullptr, nullptr) == MU_CONTENT_MISSING,
          "pending match is invisible");
  fixture.bytes[0] = 0x99;
  require(mu_content_begin_match(1, 7, path, &changed) == MU_CONTENT_INVALID && !changed,
          "commit refuses a different base");
  require(mu_content_begin_match(1, 8, "/FIXTURE.DAT", &changed) == MU_CONTENT_OK && changed,
          "commit publishes the prepared stage for the normalized base path");
  require(mu_content_begin_match(1, 8, path, &changed) == MU_CONTENT_OK && !changed,
          "repeat begin leaves the active generation in place");
  auto open = [&] {
    OpenedFile f{sh::h_disc_entrynum(path)};
    require(sh::h_disc_file(f.entry, &f.start, &f.length), "active base opens");
    return f;
  };
  auto read = [](const OpenedFile& f, uint32_t at, uint8_t* dest, uint32_t count) {
    int32_t result = -2;
    sh::h_disc_read_file(f.entry, f.start + at, dest, count,
                        [](int32_t n, void* user) { *static_cast<int32_t*>(user) = n; }, &result);
    return result;
  };
  const auto first = open();
  uint8_t dest[2]{};
  require(read(first, 0, dest, 1) == 1 && dest[0] == 0x43, "DVD reads the verified copy");
  const MuContentProvider named_provider{nullptr, [](void*, uint32_t, uint32_t, const char*) {}};
  mu_content_bind(&named_provider);
  const auto* services = mu_content_services();
  sh::g_named_content_next = sh::kNamedContentEnd;
  require(services->set_override(services->ctx, path, dest, 1) == MU_CONTENT_NO_SPACE &&
          sh::h_disc_entrynum(path) == -1, "named exhaustion refuses a new open over an active match");
  require(read(first, 0, dest, 1) == 1 && dest[0] == 0x43, "match handle survives named exhaustion");
  require(services->set_override(services->ctx, path, nullptr, 0) == MU_CONTENT_OK &&
          sh::h_disc_entrynum(path) == first.entry, "named withdrawal exposes the match again");
  mu_content_bind(nullptr);
  require(mu_content_end_match(2) == 0 && sh::h_disc_entrynum(path) == first.entry,
          "wrong epoch cannot end the active generation");
  require(mu_content_end_match(1) == 1 && mu_content_end_match(1) == 0 && open().entry == 1 &&
          !sh::h_disc_file(first.entry, &changed, &changed) &&
          mu_content_match_stage(nullptr, nullptr) == MU_CONTENT_MISSING,
          "end is idempotent and immediately restores the disc entry and retires fast-open");
  require(read(first, 0, dest, 1) == 1 && dest[0] == 0x43,
          "issued reads retain their generation through scene drain");
  require(mu_content_prepare_match(2, &request) == MU_CONTENT_INVALID,
          "changed bytes cannot satisfy the advertised digest");
  fixture.bytes.resize(33);
  hash();
  require(mu_content_prepare_match(2, &request) == MU_CONTENT_OK &&
          mu_content_begin_match(2, 8, path, &changed) == MU_CONTENT_OK,
          "a second reservation uses the remaining extent");
  const auto second = open();
  require(second.start != first.start && read(second, 32, dest, 2) == 2 && dest[0] == 0x43 && dest[1] == 0,
          "the last partial sector is padded");
  require(mu_content_prepare_match(3, &request) == MU_CONTENT_NO_SPACE,
          "active and draining generations reserve both extents");
  auto in_flight = sh::match_slots[0].lock();
  mu_content_drain_match(1);
  require(mu_content_prepare_match(3, &request) == MU_CONTENT_NO_SPACE,
          "a reader already holding the bytes prevents extent reuse after scene drain");
  in_flight.reset();
  require(mu_content_prepare_match(3, &request) == MU_CONTENT_OK && mu_content_end_match(3) == 0 &&
          sh::h_disc_entrynum(path) == second.entry, "canceling a candidate leaves its predecessor active");
  mu_content_end_match(2);
  mu_content_drain_match(2);
  require(mu_content_begin_match(3, 8, path, &changed) == MU_CONTENT_MISSING && !changed,
          "a canceled epoch cannot publish after the previous scene drains");
  fixture.bytes.resize(sh::kMatchContentSlot);
  hash();
  for (uint64_t epoch = 4; epoch < 14; ++epoch) {
    require(mu_content_prepare_match(epoch, &request) == MU_CONTENT_OK &&
            mu_content_begin_match(epoch, 8, path, &changed) == MU_CONTENT_OK,
            "maximum-size rematches reuse the bounded arena");
    const auto rematch = open();
    require(rematch.entry != first.entry && read(first, 0, dest, 1) == -1 &&
            read(rematch, 0, dest, 1) == 1 && dest[0] == 0x99,
            "a stale DVD handle cannot access a new generation, including after offset reuse");
    mu_content_end_match(epoch);
    mu_content_drain_match(epoch);
  }
  require(mu_content_prepare_match(14, &request) == MU_CONTENT_OK &&
          mu_content_begin_match(14, 8, path, &changed) == MU_CONTENT_OK &&
          mu_content_prepare_match(15, &request) == MU_CONTENT_OK && mu_content_end_match(14) == 1,
          "the next match reserves its stage while the current match is active");
  mu_content_drain_match(14);
  require(mu_content_begin_match(15, 8, path, &changed) == MU_CONTENT_OK && changed,
          "ending the current match keeps the next match's reservation");
  mu_content_end_match(15);
  mu_content_drain_match(15);
  mu_content_bind_match(nullptr);
  std::puts("match content checks passed");
}

OpenedFile open_fixture() {
  OpenedFile opened{sh::h_disc_entrynum("/FIXTURE.dat")};
  require(sh::h_disc_file(opened.entry, &opened.start, &opened.length), "open returns readable extent");
  return opened;
}

void check_reclaimed(OpenedFile opened) {
  require(!sh::h_disc_file(opened.entry, &opened.start, &opened.length), "retired entry cannot reopen");
  uint8_t dst = 0xAB;
  bool ok = true;
  require(sh::read_named_content(opened.start, &dst, 1, &ok) && !ok && dst == 0xAB,
          "retired slot fails without falling through or modifying the destination");
}

enum class NamedRule { Bytes, Lifetime, Exhaustion };

void enumerate_named_content(NamedRule rule) {
  enum Action { Publish, Withdraw, Begin, End, AcquireRead, FinishRead, EndSession, ActionCount };
  constexpr int bound = 5, traces = 7 * 7 * 7 * 7 * 7;
  constexpr uint32_t first_slot = sh::kNamedContentEnd - 2 * sh::kSlotSize;
  constexpr char path[] = "/fixture.dat";
  const MuContentProvider provider{nullptr, [](void*, uint32_t, uint32_t, const char*) {}};
  const auto* svc = mu_content_services();
  disc = archive(1);
  sh::g_paths[path] = 1;
  for (int trace = 0; trace < traces; ++trace) {
    sh::end_named_content_session();
    sh::slots.clear();  // no permitted reader survives reset of the synthetic mount
    sh::g_fst = {{0, 0, true}, {kDisc, static_cast<uint32_t>(disc.size()), false}};
    sh::g_named_content_next = first_slot;
    mu_content_bind(&provider);
    int alias = -1, held = -1, allocated = 0;
    bool bound_provider = true;
    std::vector<int> open_scopes;
    sh::NamedRead in_flight;
    int encoded = trace;
    for (int step = 0; step < bound; ++step, encoded /= ActionCount) {
      const int scoped_before = open_scopes.empty() ? -1 : open_scopes.back();
      switch (encoded % ActionCount) {
        case Publish: {
          uint8_t bytes[] = {uint8_t(31 + allocated), uint8_t(71 + allocated)};
          const auto result = svc->set_override(svc->ctx, path, bytes, sizeof bytes);
          if (!bound_provider) {
            require(result == MU_CONTENT_INVALID, "a closed provider cannot publish");
          } else if (allocated == 2) {
            require(result == MU_CONTENT_NO_SPACE, "a full arena rejects a third publication");
            alias = -2;   // publication refused for future opens
          } else {
            require(result == MU_CONTENT_OK, "a free slot accepts a publication");
            alias = allocated++;
          }
          break;
        }
        case Withdraw:
          svc->set_override(svc->ctx, path, nullptr, 0);
          alias = -1;
          break;
        case Begin:
          scope(MU_NAMED_ARCHIVE_BEGIN);
          if (bound_provider) open_scopes.push_back(alias);
          break;
        case End:
          scope(MU_NAMED_ARCHIVE_END);
          if (!open_scopes.empty()) open_scopes.pop_back();
          break;
        case AcquireRead:
          held = scoped_before;
          in_flight = held < 0 ? sh::NamedRead{} : sh::named_read_at(first_slot + held * sh::kSlotSize);
          break;
        case FinishRead:
          held = -1;
          in_flight = {};
          break;
        case EndSession:
          sh::end_named_content_session();
          bound_provider = false;
          alias = -1;
          open_scopes.clear();
          break;
      }
      const int scoped = open_scopes.empty() ? -1 : open_scopes.back();
      const auto opened = scoped >= 0 ? open_fixture() : OpenedFile{sh::h_disc_entrynum(path)};
      if (rule == NamedRule::Exhaustion) {
        const int expected = open_scopes.empty() && alias == -2 ? -2 : scoped;
        require(opened.entry == (expected == -2 ? -1 : expected + 2), "open follows the scope or reports refusal");
        require(sh::g_fst.size() == static_cast<size_t>(2 + allocated), "only successful publications grow the FST");
        require(sh::g_named_content_next == first_slot + allocated * sh::kSlotSize, "slot addresses advance exactly once");
      }
      if (rule == NamedRule::Bytes) {
        // Each scoped or in-flight read uses one immutable version, with its own zero padding.
        if (scoped >= 0) check_copy(opened.start, {uint8_t(31 + scoped), uint8_t(71 + scoped), 0});
        if (held >= 0) {
          uint8_t tail[] = {0xFF, 0xFF};
          require(in_flight.copy(first_slot + held * sh::kSlotSize + 1, tail, sizeof tail) &&
                  tail[0] == 71 + held && tail[1] == 0, "a held read keeps its original tail through retirement");
        }
      }
      if (rule == NamedRule::Lifetime) {
        // Aliases, open scopes, and active reads are the only owners of published bytes.
        for (int version = 0; version < allocated; ++version) {
          const uint32_t slot = first_slot + version * sh::kSlotSize;
          const auto expected = int(version == alias) + int(version == held) +
            std::count(open_scopes.begin(), open_scopes.end(), version);
          require(sh::slots.at(slot).file.use_count() == expected, "file owners agree with active leases");
          if (expected == 0) check_reclaimed({version + 2, slot, 2});
        }
      }
    }
  }
  sh::end_named_content_session();
  std::printf("%d named-file traces of length %d over two slots\n", traces, bound);
}

void named_content_test() {
  disc = archive(1);
  sh::g_paths["/fixture.dat"] = 1;
  sh::g_fst = {{0, 0, true}, {kDisc, static_cast<uint32_t>(disc.size()), false}};
  sh::g_fst_raw.resize(24);
  put32(sh::g_fst_raw, 8, 2);
  put32(sh::g_fst_raw, 16, kDisc);

  mu_content_bind(nullptr);
  scope(MU_NAMED_ARCHIVE_BEGIN);
  const auto retail = open_fixture();
  require(retail.entry == 1 && retail.start == kDisc && retail.length == disc.size(),
          "null provider uses the same disc entry, offset and length");
  check_copy(retail.start, disc);
  scope(MU_NAMED_ARCHIVE_END);

  const auto* svc = mu_content_services();
  uint32_t size = 0;
  uint8_t short_buffer = 0xAB;
  require(svc->read_mounted(svc->ctx, kCss, nullptr, 0, &size) == MU_CONTENT_OK && size == disc.size(),
          "raw disc size probe reads the mounted archive");
  require(svc->read_mounted(svc->ctx, kCss, &short_buffer, 1, &size) == MU_CONTENT_BUFFER_TOO_SMALL &&
          size == disc.size() && short_buffer == 0xAB, "short raw disc read reports size without copying");
  std::vector<uint8_t> raw(size);
  require(svc->read_mounted(svc->ctx, kCss, raw.data(), size, &size) == MU_CONTENT_OK && raw == disc,
          "raw disc read returns the mounted bytes");
  require(svc->read_mounted(svc->ctx, "missing.usd", nullptr, 0, &size) == MU_CONTENT_MISSING,
          "missing file is distinct from an I/O failure");
  unreadable = true;
  require(svc->read_mounted(svc->ctx, kCss, raw.data(), static_cast<uint32_t>(raw.size()), &size) ==
          MU_CONTENT_IO_ERROR, "raw disc read propagates I/O failure");
  unreadable = false;
  require(svc->mounted_owns(svc->ctx, "FIXTURE.DAT"), "mounted ownership ignores case");

  const uint8_t invalid[][3] = {{2, 'a', 'a'}, {0, 'a', 0}, {0, '.', '.'}};
  for (const auto& payload : invalid)
    require(sh::named_archive_scope_command(payload, sizeof payload, nullptr) == -2, "invalid scopes are refused");

  constexpr char named[] = "/fixture.dat";
  constexpr uint32_t chunk = 0x80000;
  FixtureProvider fixture;
  fixture.pending.assign(chunk + 1, 0x31);
  MuContentProvider provider{&fixture, FixtureProvider::refresh};
  mu_content_bind(&provider);
  provider.refresh = nullptr;  // the service copied the table
  host::options.vanilla_game = true;
  sh::g_online_test_mode = 2;
  sh::refresh_named_content(MU_CONTENT_BOOT);
  host::options.vanilla_game = false;
  sh::g_online_test_mode = -1;
  sh::refresh_named_content(MU_CONTENT_CHANGE_READY);
  require(fixture.events == std::vector<uint32_t>{MU_CONTENT_BOOT, MU_CONTENT_CHANGE_READY},
          "registered provider receives startup and change-ready notifications");

  scope(MU_NAMED_ARCHIVE_BEGIN);
  const auto first = open_fixture();  // size probe closes before DevCom starts the queued reads
  require(first.length == chunk + 1 && first.entry != retail.entry, "provider has a fresh entry");
  scope(MU_NAMED_ARCHIVE_BEGIN);  // a second load pins the same generation
  check_copy(first.start, std::vector<uint8_t>(chunk, 0x31));
  require(fixture.pending.empty(), "the provider can discard its input buffer immediately");

  std::promise<void> acquired, resume;
  auto resume_read = resume.get_future();
  auto pending_read = std::async(std::launch::async, [&] {
    const auto read = sh::named_read_at(first.start + chunk);
    acquired.set_value();
    resume_read.wait();
    uint8_t tail[4]{};
    return read.copy(first.start + chunk, tail, sizeof tail) &&
           tail[0] == 0x31 && tail[1] == 0 && tail[2] == 0 && tail[3] == 0;
  });
  acquired.get_future().wait();

  uint8_t replacement[] = {0x49, 0x50, 0x51};
  const auto publish = [&] {
    require(svc->set_override(svc->ctx, named, replacement, sizeof replacement) == MU_CONTENT_OK,
            "publish the next immutable generation");
  };
  const auto withdraw = [&] {
    require(svc->set_override(svc->ctx, named, nullptr, 0) == MU_CONTENT_OK, "withdraw the alias");
  };
  publish();
  require(open_fixture().entry == first.entry, "repeated lookup within a queued load keeps the probe's entry");
  check_copy(first.start + chunk, {0x31, 0, 0, 0});
  scope(MU_NAMED_ARCHIVE_BEGIN);
  const auto second = open_fixture();
  require(second.entry != first.entry && second.start > first.start && second.length == sizeof replacement,
          "new scope sees the replacement's distinct ID, offset and size");
  withdraw();
  replacement[0] = 0;
  uint8_t output[4]{};
  require(sh::jukebox_disc_read(second.start, output, sizeof output) &&
          output[0] == 0x49 && output[1] == 0x50 && output[2] == 0x51 && output[3] == 0,
          "worker dispatch holds the withdrawn bytes and serves zero padding");
  require(!sh::jukebox_disc_read(second.start + second.length, output, 1) &&
          !sh::jukebox_disc_read(second.start + 1, output, 0x10000),
          "reads may neither start after EOF nor cross the slot");
  scope(MU_NAMED_ARCHIVE_END);
  check_reclaimed(second);

  publish();
  scope(MU_NAMED_ARCHIVE_BEGIN);
  const auto canceled = open_fixture();
  withdraw();
  scope(MU_NAMED_ARCHIVE_END);  // canceled before its first dispatch
  check_reclaimed(canceled);

  scope(MU_NAMED_ARCHIVE_END);
  require(open_fixture().entry == first.entry, "closing one load leaves the other load pinned");
  mu_content_bind(nullptr);
  const auto events = fixture.events.size();
  scope(MU_NAMED_ARCHIVE_BEGIN);
  require(open_fixture().entry == retail.entry && fixture.events.size() == events,
          "new loads fall back after unbind and the old provider is silent");
  scope(MU_NAMED_ARCHIVE_END);
  require(open_fixture().entry == first.entry, "an older scoped load survives unbinding");
  scope(MU_NAMED_ARCHIVE_END);
  resume.set_value();
  require(pending_read.get(), "in-flight read finishes after replacement, withdrawal and scope end");
  check_reclaimed(first);

  provider.refresh = FixtureProvider::refresh;
  mu_content_bind(&provider);
  const MuContentProvider accept_any_name{nullptr, [](void*, uint32_t, uint32_t, const char*) {}};
  mu_content_bind(&accept_any_name);
  // The smallest syntactically valid request carries one path byte. Spaces in
  // a basename survive normalization and case folding during publication.
  scope(MU_NAMED_ARCHIVE_BEGIN, "x");
  scope(MU_NAMED_ARCHIVE_END, "x");
  const uint8_t named_with_space[] = {0xA7, 0xDF};
  require(svc->set_override(svc->ctx, "/One File.dat", named_with_space, sizeof named_with_space) == MU_CONTENT_OK,
          "portable file names may contain a space");
  scope(MU_NAMED_ARCHIVE_BEGIN, "ONE FILE.DAT");
  const int entry = sh::h_disc_entrynum("/one file.dat");
  uint32_t named_offset = 0, named_size = 0;
  require(sh::h_disc_file(entry, &named_offset, &named_size) && named_size == sizeof named_with_space,
          "scoped open resolves the normalized name");
  check_copy(named_offset, {0xA7, 0xDF});
  scope(MU_NAMED_ARCHIVE_END, "One FILE.dat");
  require(svc->set_override(svc->ctx, "/One File.dat", nullptr, 0) == MU_CONTENT_OK,
          "withdrawal drops the alias after its scope closes");
  sh::g_paths["/system.dat"] = static_cast<int32_t>(sh::g_fst.size());
  sh::g_fst.push_back({sh::kSystemFileBase, 2, false});
  sh::g_system_files.push_back({"/system.dat", sh::kSystemFileBase, {0x21, 0x42}});
  uint8_t patched[2]{};
  require(svc->read_presentation_base(svc->ctx, "/SYSTEM.DAT", patched, sizeof patched, &size) == MU_CONTENT_OK &&
          size == 2 && patched[0] == 0x21 && patched[1] == 0x42, "presentation reads the patched system file");
  require(svc->set_presentation(svc->ctx, "/system.dat", named_with_space, sizeof named_with_space) == MU_CONTENT_OK,
          "publish the menu presentation");
  const int presented = sh::h_disc_entrynum("system.dat");
  require(sh::h_disc_file(presented, &named_offset, &named_size) && named_offset >= sh::kNamedContentBase,
          "an unscoped menu load sees the presentation");
  check_copy(named_offset, {0xA7, 0xDF});
  require(svc->set_presentation(svc->ctx, "/system.dat", nullptr, 0) == MU_CONTENT_OK &&
          sh::h_disc_entrynum("system.dat") == sh::g_paths["/system.dat"], "Default restores the patched system entry");
  sh::g_system_files.clear();
  mu_content_bind(&provider);
  sh::g_named_content_next = sh::kNamedContentEnd - sh::kSlotSize;
  publish();
  scope(MU_NAMED_ARCHIVE_BEGIN);
  const auto evicted = open_fixture();
  require(svc->set_override(svc->ctx, named, replacement, sizeof replacement) == MU_CONTENT_NO_SPACE,
          "exhaustion refuses new opens without reusing an ID or slot");
  scope(MU_NAMED_ARCHIVE_BEGIN);
  require(sh::h_disc_entrynum(named) == -1, "the next open reports the exhausted alias");
  scope(MU_NAMED_ARCHIVE_END);
  require(open_fixture().entry == evicted.entry, "already pinned entry still works at exhaustion");
  sh::end_named_content_session();  // drop an unfinished queued entry at session eviction
  check_reclaimed(evicted);
  require(open_fixture().entry == retail.entry, "session eviction restores the disc");
  std::puts("named content publication and lease checks passed");
}
}  // namespace

int main(int argc, char** argv) {
  sh::g_fst = {{0, 0, true}, {kDisc, 100, false}, {kDisc, 100, false}, {kAudio, 128, false}};
  std::map<std::string, std::vector<uint32_t>> mounted;
  const auto visitor = [](void* result, const char* path, uint32_t offset) -> int32_t {
    auto& entries = *static_cast<std::map<std::string, std::vector<uint32_t>>*>(result);
    entries[path].push_back(offset);
    return 1;
  };
  const auto* content = mu_content_services();
  require(content->visit_file_paths(content->ctx, MU_FILE_PATH_MOUNTED, visitor, &mounted) == MU_CONTENT_OK &&
              mounted[kPath] == std::vector<uint32_t>{kDisc} &&
              mounted["/audio/fixture.hps"] == std::vector<uint32_t>{kAudio},
          "mounted paths report their file offsets");
  if (argc == 2 && std::strcmp(argv[1], "--match-content") == 0) {
    match_content_test();
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "--named-content") == 0) {
    named_content_test();
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "--version-bytes") == 0) {
    enumerate_named_content(NamedRule::Bytes);
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "--lease-lifetime") == 0) {
    enumerate_named_content(NamedRule::Lifetime);
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "--slot-exhaustion") == 0) {
    enumerate_named_content(NamedRule::Exhaustion);
    return 0;
  }
#if MU_EXTRA_MOD_CATEGORY
  require(argc == 2, "supply a scratch folder");
  const auto* services = mu_content_services();
  mm::configure((fs::u8path(argv[1]) / "settings.ini").u8string(), services);
  const auto provider = mm::provider(services, [] { return host::release_scope::on(5); });
  mu_content_bind(&provider);
  disc = archive(1);
  const auto first = archive(3, 129);
  constexpr uint32_t first_extent = 160;  // DVD transfer rounds 129 up to 32-byte alignment
  const auto second = archive(4, 130);
  sh::g_fst = {{0, 0, true}, {kDisc, 128, false}, {kDisc, 128, false}, {kAudio, 4, false}};
  sh::g_fst_raw.resize(24);
  put32(sh::g_fst_raw, 8, 2);
  put32(sh::g_fst_raw, 16, kDisc);

  const auto scope = [](uint8_t operation) {
    std::vector<uint8_t> request{operation};
    request.insert(request.end(), kCss, kCss + sizeof(kCss) - 1);
    require(sh::named_archive_scope_command(request.data(), static_cast<uint32_t>(request.size()), nullptr) == 0,
            "CSS scope command succeeds");
  };
  const auto peek = [&] {
    scope(MU_NAMED_ARCHIVE_BEGIN);
    const auto opened = sh::h_disc_entrynum(kCss);
    scope(MU_NAMED_ARCHIVE_END);
    return opened;
  };
  static bool online = false;
  host::cosmetics::set_online_probe([] { return online; });

  mm::Installed pack;
  pack.target = kCss;
  pack.name = "Fixture CSS";
  pack.file_id = 1;
  std::string why;
  require(mm::install(pack, first, disc, "", &why), "seed first archive");
  host::release_scope::set_setting(5, false);
  sh::refresh_named_content(MU_CONTENT_BOOT);
  require(peek() == 1, "Menus off suppresses publication");
  host::release_scope::set_setting(5, true);
  host::options.vanilla_game = true;
  require(peek() == 1, "vanilla-game suppresses publication");
  host::options.vanilla_game = false;
  host::gameplay::vanilla_only_session = true;
  require(peek() == 1, "vanilla-only suppresses publication");
  host::gameplay::vanilla_only_session = false;

  find_result = host::DiscFileResult::ReadFailed;
  require(peek() == 1, "raw FST failure falls back and leaves the key retryable");
  find_result = host::DiscFileResult::Found;
  unreadable = true;
  require(peek() == 1, "raw file read failure falls back and leaves the key retryable");
  unreadable = false;
  scope(MU_NAMED_ARCHIVE_BEGIN);
  const int old_entry = sh::h_disc_entrynum(kCss);
  uint32_t old_start, old_length;
  require(old_entry == 4 && sh::h_disc_file(old_entry, &old_start, &old_length) &&
          old_start == sh::kNamedContentBase && old_length == first.size(), "first eligible refresh publishes a new slot");
  check_copy(old_start, first);
  require(peek() == old_entry && sh::g_fst.size() == 5, "unchanged key reuses its entry");
  pack.file_id = 2;
  require(mm::install(pack, second, disc, "", &why), "replace the selected archive");
  online = true;
  require(peek() == old_entry, "online before-open keeps the existing alias without draining a ready change");
  sh::refresh_named_content(MU_CONTENT_CHANGE_READY);
  scope(MU_NAMED_ARCHIVE_BEGIN);
  const int new_entry = sh::h_disc_entrynum(kCss);
  uint32_t new_start, new_length;
  require(new_entry != old_entry && sh::h_disc_file(new_entry, &new_start, &new_length) &&
          new_start == old_start + first_extent && new_length == second.size(),
          "a Gallery drain can publish a ready change while online");
  check_copy(old_start, first);
  check_copy(new_start, second);
  check_copy(old_start + old_length - 1, {first.back(), 0, 0, 0});

  require(mm::remove("m2", &why), "remove installed archive");
  require(peek() == new_entry, "online before-open also defers a removal");
  sh::refresh_named_content(MU_CONTENT_CHANGE_READY);
  require(peek() == 1, "draining the removal restores the disc for new loads");
  check_copy(new_start, second);
  scope(MU_NAMED_ARCHIVE_END);
  require(!sh::h_disc_file(new_entry, &new_start, &new_length), "withdrawn copy is reclaimed when its scope ends");
  require(sh::h_disc_entrynum(kCss) == old_entry, "older queued operation still sees the initial generation");
  scope(MU_NAMED_ARCHIVE_END);
  require(!sh::h_disc_file(old_entry, &old_start, &old_length), "last scope retires the first generation");
  online = false;
  check_copy(kDisc, disc);
  check_copy(kAudio, {0xAB, 0xAB, 0xAB, 0xAB});

  sh::g_named_content_next = sh::kNamedContentEnd - first_extent;
  pack.file_id = 4;
  require(mm::install(pack, first, disc, "", &why) && peek() > 2, "last slot fits exactly");
  require(sh::g_named_content_next == sh::kNamedContentEnd, "arena reaches its upper bound");
  const size_t entries = sh::g_fst.size();
  pack.file_id = 5;
  require(mm::install(pack, second, disc, "", &why), "seed one replacement past the end");
  require(peek() == -1 && sh::g_fst.size() == entries, "full range reports the failed open without appending");

  bool ok = true;
  uint8_t untouched = 0xEE;
  require(sh::read_named_content(sh::kNamedContentBase + 0x90000, &untouched, 1, &ok) && !ok,
          "an unallocated offset in the reserved range fails without falling through");
  mu_content_bind(nullptr);
  const auto replay_provider = mm::provider(services, [] { return true; });
  mu_content_bind(&replay_provider);
  sh::g_online_test_mode = 0;
  sh::refresh_named_content(MU_CONTENT_BOOT);
  sh::g_online_test_mode = -1;
  sh::g_named_content_next = sh::kNamedContentEnd - 0x20000;
  require(peek() == 1 && sh::g_fst.size() == entries, "boot suppression stays latched during refresh");
  std::puts("menu archive provider checks passed");
#else
  require(false, "only the named-content fixture is present in this build");
#endif
}
