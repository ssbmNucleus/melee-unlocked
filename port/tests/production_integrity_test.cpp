// Retail disc identity and launch policy checks. Never boots a game.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "retail_disc_identity.h"
#include "test_env.h"
#include "public_build.h"
#include "gameplay_policy.h"
#include "sysgen_paths.h"
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
namespace fs = std::filesystem;

// The production native C functions are generated verbatim at configure time.
#include "mu_host.h"
static const MuHostApi* mu_host = nullptr;
static bool native_online = false, native_pending = false, native_replay = false, native_option = false;
static int mu_online_active() { return native_online; }
static int mu_online_pending() { return native_pending; }
static int mu_replay_abi_active() { return native_replay; }
static int mu_option2_offline(unsigned) { return native_option && !native_online && !native_pending; }
static int mu_cpu_ai_any_20xx() { return 0; }   // no CPU AI picker choice here (shim/mu_cpu_ai.c)
static constexpr unsigned MU_OPTION2_20XX_CPUS = MU_GAME_OPTION2_20XX_CPUS;
#include "mu_native_test_policy.inc"
#include "../../sourceport/game/include/mu_log_id.h"
static void set_env(const char* name, const char* value) {
#ifdef _WIN32
  CHECK(_putenv_s(name, value ? value : "") == 0);
#else
  CHECK(value ? setenv(name, value, 1) == 0 : unsetenv(name) == 0);
#endif
}
static int native_ai_test(const std::string& mode) {
  host::gameplay::vanilla_only_session = mode == "--native-ai-vanilla";
  MuHostApi api{}; api.version = MU_HOST_API_VERSION; api.test_getenv = host::test_env::getenv; mu_host = &api;
  set_env("MELEE_TEST_20XX_AI", "1");
  const bool restricted = host::public_build::kOn;   // a public build's hooks read nothing
  CHECK(bool(mu_20xx_ai_enabled()) == !restricted);
  native_online = true; CHECK(!mu_20xx_ai_enabled()); native_online = false;
  native_pending = true; CHECK(!mu_20xx_ai_enabled()); native_pending = false;
  native_replay = true; CHECK(!mu_20xx_ai_enabled()); native_replay = false;
  set_env("MELEE_TEST_20XX_AI", nullptr); return 0;
}
static void write(const fs::path& path, const std::vector<uint8_t>& bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary); out.write((const char*)bytes.data(), bytes.size()); CHECK(out.good());
}
static uint32_t be(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
static void put(std::vector<uint8_t>& v, size_t at, uint32_t n) {
  for (int i = 3; i >= 0; --i) { v[at+i] = uint8_t(n); n >>= 8; }
}
static std::vector<uint8_t> image() {
  std::vector<uint8_t> v(0x8000);
  std::memcpy(v.data(), "GALE01", 6); v[7] = 2; put(v, 0x1c, 0xc2339f3d);
  put(v, 0x420, 0x3000); put(v, 0x424, 0x3800); put(v, 0x428, 0x40);
  put(v, 0x3000, 0x100); put(v, 0x3090, 16);
  put(v, 0x3800, 0x01000000); put(v, 0x3808, 2);
  put(v, 0x380c, 1); put(v, 0x3810, 0x6000); put(v, 0x3814, 5);
  std::memcpy(v.data()+0x3819, "a.dat", 6); std::memcpy(v.data()+0x6000, "hello", 5);
  return v;
}
static void environment_tests() {
  set_env("MELEE_TEST_20XX_AI", "1"); set_env("MELEE_SNAPSHOT_EXCLUDE", "1-2");
  if (host::public_build::kOn) {
    // NUCLEUS_PUBLIC_BUILD: the test hooks' reads answer nothing, set or not, in any session; the
    // agent copy's lock is not a test hook and still reads the environment.
    host::test_env::automated = true;
    for (bool vanilla : {false, true}) {
      host::gameplay::vanilla_only_session = vanilla;
      CHECK(!host::test_env::getenv("MELEE_TEST_20XX_AI")); CHECK(!host::test_env::getenv("MELEE_SNAPSHOT_EXCLUDE"));
      CHECK(!host::test_env::automated_getenv("MELEE_TEST_20XX_AI"));
    }
    host::test_env::automated = false; host::gameplay::vanilla_only_session = false;
    set_env("MELEE_AGENT_COPY", "1"); CHECK(host::test_env::agent_copy()); set_env("MELEE_AGENT_COPY", nullptr);
    set_env("MELEE_TEST_20XX_AI", nullptr); set_env("MELEE_SNAPSHOT_EXCLUDE", nullptr);
    return;
  }
  CHECK(std::strcmp(host::test_env::getenv("MELEE_TEST_20XX_AI"), "1") == 0);
  CHECK(host::test_env::getenv("MELEE_SNAPSHOT_EXCLUDE"));
  host::gameplay::vanilla_only_session = true;
  CHECK(host::test_env::getenv("MELEE_TEST_20XX_AI")); CHECK(host::test_env::getenv("MELEE_SNAPSHOT_EXCLUDE"));
  host::gameplay::vanilla_only_session = false;
  CHECK(host::test_env::getenv("MELEE_TEST_20XX_AI"));
  set_env("MELEE_TEST_20XX_AI", nullptr); set_env("MELEE_SNAPSHOT_EXCLUDE", nullptr);
}
// The game library's mu_log_id names a code (another player's, a lobby's) as the host's log_id does:
// the text itself in a development build, the same "id-" and six hex digits in a public build.
static void log_id_tests() {
  for (const char* code : {"ABCD#123", "TEAMS9", "x"}) {
    char out[16];
    const std::string id = host::public_build::log_id(code);
    CHECK(id == mu_log_id(code, out));
    CHECK((id == code) == !host::public_build::kOn);
    if (host::public_build::kOn) CHECK(id.size() == 9 && id.compare(0, 3, "id-") == 0);
  }
  char out[16];
  CHECK(std::strcmp(mu_log_id("", out), "") == 0 && host::public_build::log_id("").empty());
}
static void path_tests(const fs::path& root) {
  using host::sysgen::resolve_ancestors; using host::sysgen::outside_build;
  const auto build = root / "build", data = root / "data";
  fs::create_directories(build / "sub"); fs::create_directories(data);
  std::error_code ec;
  const auto physical = resolve_ancestors(root, ec); CHECK(!ec);
  // From the temp folder's parent: on Windows the build (E:) and temp (C:) can be on different drives,
  // where no relative path between them exists.
  const auto saved_cwd = fs::current_path();
  fs::current_path(root.parent_path());
  const auto relative = root.lexically_relative(fs::current_path()) / "data/../new/missing";
  CHECK(resolve_ancestors(relative, ec) == physical / "new/missing" && !ec);
  fs::current_path(saved_cwd);
  CHECK(resolve_ancestors(data / "./../build/sub/..", ec) == physical / "build" && !ec);
  CHECK(outside_build(build, data / "missing/file", ec) && !ec);
  CHECK(!outside_build(build, build / "missing/file", ec) && !ec);
  CHECK(!outside_build(build, build / "sub", ec) && !ec);
  // Same-name prefix is outside; compare components/identities, never string prefixes.
  fs::create_directories(root / "build-other");
  CHECK(outside_build(build, root / "build-other/file", ec) && !ec);
  fs::create_directory_symlink(build / "sub", data / "into-build", ec);
  // Creating links may require Developer Mode on Windows; the lead also runs these on macOS.
#ifdef _WIN32
  if (ec) { std::cout << "symlink fixtures unavailable: " << ec.message() << '\n'; return; }
#else
  CHECK(!ec);
#endif
  CHECK(resolve_ancestors(data / "into-build/new/file", ec) == physical / "build/sub/new/file" && !ec);
  CHECK(!outside_build(build, data / "into-build/new/file", ec) && !ec);
#ifdef _WIN32
  // Windows collapses ".." by the path text before a link is followed (GetFullPathNameW, and
  // CreateFileW does the same), so a write to into-build/../file really lands in data/file.
  CHECK(resolve_ancestors(data / "into-build/../file", ec) == physical / "data/file" && !ec);
#else
  CHECK(resolve_ancestors(data / "into-build/../file", ec) == physical / "build/file" && !ec);
#endif
  fs::create_directory_symlink(data, build / "out", ec); CHECK(!ec);
  CHECK(outside_build(build, build / "out/new/file", ec) && !ec);
  fs::create_directory_symlink(build, root / "build-alias", ec); CHECK(!ec);
  CHECK(!outside_build(root / "build-alias", build / "new/file", ec) && !ec);
  fs::create_directory_symlink(build / "missing", data / "dangling", ec); CHECK(!ec);
  CHECK(!outside_build(build, data / "dangling/file", ec) && bool(ec));
  fs::create_symlink("loop", data / "loop", ec); CHECK(!ec);
  CHECK(resolve_ancestors(data / "loop/file", ec).empty() && bool(ec));
}
static int real_disc(const fs::path& root) {
  const char* path = std::getenv("MELEE_TEST_ISO");
  if (!path || !*path) {
    std::cout << "MELEE_TEST_ISO unset; skipping retail disc checks\n";
    return 77;
  }
  const auto iso = fs::u8path(path);
  CHECK(host::is_retail_disc(iso));
  // Copy only the authentic DOL into a small fixture with different content.
  std::ifstream source(iso, std::ios::binary);
  uint8_t boot[0x440];
  CHECK(bool(source.read((char*)boot, sizeof boot)));
  std::vector<uint8_t> fixture(0x500000);
  const auto tiny = image();
  std::copy(tiny.begin(), tiny.end(), fixture.begin());
  put(fixture, 0x420, 0x8000);
  source.seekg(be(boot + 0x420));
  CHECK(bool(source.read((char*)fixture.data() + 0x8000, 0x4385e0)));
  const auto modified = root / "modified.iso";
  write(modified, fixture);
  CHECK(!host::is_retail_disc(modified));
  std::cout << "Retail disc accepted and modified disc refused\n";
  return 0;
}
int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]).find("--native-ai-") == 0) return native_ai_test(argv[1]);
  const bool real = argc == 2 && std::string(argv[1]) == "--real-disc";
  const auto root = fs::temp_directory_path() / ("mu-integrity-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  int result = 0;
  if (real) result = real_disc(root);
  else { environment_tests(); log_id_tests(); path_tests(root); }
  fs::remove_all(root); return result;
}
