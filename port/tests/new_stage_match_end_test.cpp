// SPDX-License-Identifier: GPL-2.0-or-later
#include "source_host_internal.h"
#include "../mods/new_stage_provider.h"
#include "new_stages.h"

namespace fs = std::filesystem;
namespace ns = host::new_stages;
namespace sh = source_port::host_internal;

namespace {
constexpr char kBase[] = "GrNLa.dat";
constexpr char kPath[] = "/grnla.dat";
constexpr uint32_t kDisc = 0x10000;
const std::vector<uint8_t>* retail_stage;
}

namespace host {
DiscFileResult fixture_disc_find_file(const std::string& name, uint32_t* offset, uint32_t* size) {
  if (!retail_stage || name != kBase) return DiscFileResult::Missing;
  *offset = kDisc;
  *size = static_cast<uint32_t>(retail_stage->size());
  return DiscFileResult::Found;
}

bool fixture_disc_read(uint32_t offset, void* dst, uint32_t size) {
  if (!retail_stage || offset != kDisc || size != retail_stage->size()) return false;
  std::memcpy(dst, retail_stage->data(), size);
  return true;
}
}  // namespace host

namespace source_port::host_internal {
std::unordered_map<std::string, int32_t> g_paths{{kPath, 1}};
}

#define MU_TEST_SOURCE_DISC
#include "test_fixtures.h"
#undef MU_TEST_SOURCE_DISC

int test_new_stage_match_end(const std::vector<uint8_t>& retail, const std::vector<uint8_t>& custom) {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = fs::current_path() / ("mu_new_stage_match_end_" + std::to_string(stamp));
  std::error_code ec;
  if (!fs::create_directory(dir, ec)) {
    std::puts("fixture setup failed: could not make stage catalog directory");
    return 2;
  }
  struct Cleanup {
    const fs::path& dir;
    ~Cleanup() { std::error_code ec; fs::remove_all(dir, ec); }
  } cleanup{dir};
  ns::configure((dir / "settings.ini").u8string());
  ns::Installed info;
  info.base = kBase;
  info.name = "Fixture Stage";
  info.file_id = 1;
  std::string why;
  if (!ns::install(info, custom, retail, "", &why)) {
    std::printf("fixture setup failed: %s\n", why.c_str());
    return 2;
  }
  retail_stage = &retail;
  sh::g_fst = {{0, 0, true}, {kDisc, static_cast<uint32_t>(retail.size()), false}};
  const ns::Context context{[]() -> uint32_t { return 0; }, [] { return -1; }, 2, 3, {}};
  const auto provider = ns::provider(mu_content_services(), context);
  mu_content_bind_match(&provider);
  const uint8_t list[] = {0, 0, 0}, pick[] = {2, 0};
  uint8_t reply[4096]{};
  uint32_t used = 0, changed = 0;
  if (mu_content_stage_select(list, sizeof list, reply, sizeof reply, &used) != MU_CONTENT_OK ||
      used < 3 || reply[0] != 1 || reply[1] != 1 ||
      mu_content_stage_select(pick, sizeof pick, reply, sizeof reply, &used) != MU_CONTENT_OK ||
      used != 3 || reply[0] != 1) {
    std::puts("fixture setup failed: could not pick the custom stage");
    return 2;
  }
  const uint8_t kind = ns::stage_kind(kBase);
  const MuMatchContentRequest request{MU_MATCH_LOCAL, 0, -1, kind, {}};
  if (mu_content_prepare_match(1, &request) != MU_CONTENT_OK ||
      mu_content_begin_match(1, kind, kBase, &changed) != MU_CONTENT_OK || !changed ||
      mu_content_match_stage(nullptr, nullptr) != MU_CONTENT_OK) {
    std::puts("fixture setup failed: the picked stage was not committed");
    return 2;
  }

  const auto read = [](const std::vector<uint8_t>& expected) {
    const int32_t entry = sh::h_disc_entrynum(kBase);
    uint32_t start = 0, length = 0;
    if (!sh::h_disc_file(entry, &start, &length) || length != expected.size()) return false;
    std::vector<uint8_t> bytes(length);
    int32_t result = -1;
    sh::h_disc_read_file(entry, start, bytes.data(), length,
                         [](int32_t n, void* user) { *static_cast<int32_t*>(user) = n; }, &result);
    return result == static_cast<int32_t>(length) && bytes == expected;
  };
  if (!read(custom)) {
    std::puts("fixture setup failed: the match did not read the selected bytes");
    return 2;
  }
  if (!mu_content_end_match(1) || !read(retail) ||
      mu_content_match_stage(nullptr, nullptr) != MU_CONTENT_MISSING) {
    std::puts("FAIL: the first open after match retirement did not read the retail stage");
    return 1;
  }
  mu_content_clear_stage_selection();
  mu_content_drain_match(1);
  if (mu_content_prepare_match(2, &request) != MU_CONTENT_MISSING || !read(retail)) {
    std::puts("FAIL: another match without a pick retained the previous custom stage");
    return 1;
  }
  mu_content_bind_match(nullptr);
  return 0;
}
