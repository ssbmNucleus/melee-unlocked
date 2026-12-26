"""Exercise the host match-content command against a deterministic stage provider."""
from online_menu_test import OnlineMenuTest, ROOT, fixture


def main():
    path = ROOT / "port/app/source_host_match_content.cpp"
    production = path.read_text(encoding="utf-8").replace('#include "source_host_internal.h"', '')
    OnlineMenuTest().compile_fixture("match-content-command-owner", STUBS + production + CHECKS,
                                     "-I", str(ROOT / "port/runtime/abi"))


STUBS = r'''
#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "mu_commands.h"
#include "mu_content_service.h"

namespace host {
constexpr int kReplayRefusedExit = 5;
int exits;
void request_exit(int why) { assert(why == kReplayRefusedExit); ++exits; }
void log(const char*, ...) {}
}
namespace source_p2p { bool requested() { return false; } }
namespace slippi::online { int session_mode() { return 2; } }
extern int32_t visible;
namespace source_port::host_internal {
uint32_t named_content_flags(uint32_t event) {
  assert(event == MU_CONTENT_CHANGE_READY);
  return MU_CONTENT_ONLINE_ACTIVE;
}
int32_t active_match_entry() { return visible; }
}

uint64_t pending, active, last_drained;
int32_t visible = -1;
int reserve_calls, stage_clears, canceled;
bool allow_local_stage = true, refuse = false;
MuStageIdentity selected{8, {9}, "Fixture Stage"};
MuMatchContentRequest most_recent{};
int32_t mu_content_prepare_match(uint64_t epoch, const MuMatchContentRequest* request) {
  assert(epoch != 0 && request && request->flags == MU_CONTENT_ONLINE_ACTIVE);
  assert(request->base_kind == selected.base_kind);
  ++reserve_calls;
  most_recent = *request;
  if (refuse || (request->source == MU_MATCH_LOCAL && !allow_local_stage))
    return MU_CONTENT_MISSING;
  pending = epoch;
  return MU_CONTENT_OK;
}
int32_t mu_content_begin_match(uint64_t epoch, uint16_t kind, const char* path, uint32_t* changed) {
  if (kind != selected.base_kind || std::strcmp(path, "Fixture.dat") != 0) return MU_CONTENT_INVALID;
  if (active == epoch) return MU_CONTENT_OK;
  if (pending != epoch) return MU_CONTENT_MISSING;
  active = epoch;
  pending = 0;
  visible = 17;
  *changed = 1;
  return MU_CONTENT_OK;
}
uint32_t mu_content_end_match(uint64_t epoch) {
  if (!epoch) return 0;
  if (pending == epoch) { pending = 0; ++canceled; }
  if (active != epoch) return 0;
  active = 0;
  visible = -1;
  return 1;
}
void mu_content_drain_match(uint64_t epoch) { last_drained = epoch; }
void mu_content_clear_stage_selection() { ++stage_clears; }
int32_t mu_content_prepare_stage_presentation(const char*) { return 0; }
int32_t mu_content_match_stage(MuStageIdentity* identity, MuStageBase*) {
  if (!active) return MU_CONTENT_MISSING;
  if (identity) *identity = selected;
  return MU_CONTENT_OK;
}
'''

CHECKS = r'''
int main() {
  using namespace source_port::host_internal;
  uint8_t out[4] = {};
  uint32_t used = 0;
  const uint8_t query[] = {MU_MATCH_CONTENT_QUERY}, end[] = {MU_MATCH_CONTENT_END};
  std::vector<uint8_t> begin{MU_MATCH_CONTENT_BEGIN, 0, selected.base_kind};
  const std::string name = "Fixture.dat";
  begin.insert(begin.end(), name.begin(), name.end());
  const auto command = [&](const auto& request, uint32_t size) {
    return match_content_command(request, size, out, sizeof out, &used);
  };
  const auto start = [&] { return command(begin.data(), begin.size()); };
  assert(command(query, 1) == 0 && used == 4 && out[0] == 255 && out[3] == 255);
  assert(start() == 0 && used == 1 && out[0] == 1 && active);
  assert(most_recent.source == MU_MATCH_LOCAL && most_recent.online_mode == 2);
  assert(command(query, 1) == 0 && used == 4 && out[0] == 0 && out[3] == 17);
  assert(start() == 0 && used == 1 && out[0] == 0);
  begin[2] = 9;
  assert(start() == -2 && used == 0);
  begin[2] = selected.base_kind;
  int previous = reserve_calls;
  assert(reserve_match_stage(MU_MATCH_PEER, 2, selected.base_kind, &selected));
  assert(reserve_calls == previous);
  const auto first = active;
  assert(command(end, 1) == 0 && out[0] == 1 && stage_clears == 1 && last_drained == first && !active);
  assert(command(end, 1) == 0 && out[0] == 0);

  allow_local_stage = false;
  assert(start() == 0 && out[0] == 0 && !active);
  assert(reserve_match_stage(MU_MATCH_REPLAY, -1, selected.base_kind, &selected));
  auto reserved = pending;
  assert(reserved > first && most_recent.source == MU_MATCH_REPLAY && most_recent.online_mode == -1);
  assert(reserve_match_stage(MU_MATCH_PEER, 2, selected.base_kind, nullptr) && pending == reserved);
  assert(reserve_match_stage(MU_MATCH_REPLAY, -1, selected.base_kind, nullptr) && pending == 0 && canceled == 1);
  refuse = true;
  assert(!reserve_match_stage(MU_MATCH_PEER, 2, selected.base_kind, &selected) && !pending);
  refuse = false;
  assert(reserve_match_stage(MU_MATCH_PEER, 2, selected.base_kind, &selected));
  begin.back() = 'x';
  assert(start() == -2 && host::exits == 1 && !pending && !active);
  begin.back() = 't';
  assert(reserve_match_stage(MU_MATCH_PEER, 2, selected.base_kind, &selected));
  assert(start() == 0 && out[0] == 1 && visible == 17);
  assert(most_recent.required_stage.sha256[0] == 9);
}
'''


def check_publication_rollback():
    source = (ROOT / "port/app/source_host_content.cpp").read_text(encoding="utf-8")
    function = "\n".join(fixture.extract(source, name) for name in ("publish_alias", "set_override", "set_presentation"))
    OnlineMenuTest().compile_fixture("named-publication-rollback", r'''
#include <cassert>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "mu_content_service.h"
struct PublicationError {};
struct FstEntry { uint32_t start, length; bool directory; };
bool fail_fst, fail_alias;
struct FixtureFst : std::vector<FstEntry> {
  void push_back(FstEntry entry) {
    if (fail_fst) throw PublicationError{};
    std::vector<FstEntry>::push_back(entry);
  }
} g_fst;
struct NamedFile {
  NamedFile(int32_t id, std::string name, const uint8_t* data, uint32_t size, bool) :
    entry(id), path(std::move(name)), bytes(data, data + size) {}
  const int32_t entry;
  const std::string path;
  const std::vector<uint8_t> bytes;
};
using FileLease = std::shared_ptr<const NamedFile>;
struct AliasMap : std::map<std::string, FileLease> {
  void insert_or_assign(const std::string& name, FileLease file) {
    if (fail_alias) throw PublicationError{};
    std::map<std::string, FileLease>::insert_or_assign(name, std::move(file));
  }
} aliases;
struct Slot { uint32_t end; std::weak_ptr<const NamedFile> file; };
std::map<uint32_t, Slot> slots;
std::mutex slot_mutex;
constexpr uint32_t kSlotSize = 32, kNamedContentEnd = 0x1000;
uint32_t g_named_content_next = 0x100;
MuContentProvider bound_provider{nullptr, [](void*, uint32_t, uint32_t, const char*) {}};
std::string content_path(const char* path) { return path; }
namespace host { void log(const char*, ...) {} }
''' + function + r'''
int main() {
  g_fst.push_back({0x10, 4, false});
  const uint8_t replacement[]{0x12, 0x34};
  for (const auto publish : {set_override, set_presentation}) {
    for (const bool before_fst_append : {true, false}) {
      fail_fst = before_fst_append;
      fail_alias = !before_fst_append;
      bool threw = false;
      try {
        publish(nullptr, "/fixture.dat", replacement, sizeof replacement);
      } catch (const PublicationError&) {
        threw = true;
      }
      assert(threw && g_fst.size() == 1 && g_fst[0].start == 0x10);
      assert(g_named_content_next == 0x100 && slots.empty() && aliases.empty());
    }
  }
  fail_fst = fail_alias = false;
  assert(set_override(nullptr, "/fixture.dat", replacement, sizeof replacement) == MU_CONTENT_OK);
  assert(g_fst.size() == 2 && g_fst[1].start == 0x100 && g_fst[1].length == 2 && slots.size() == 1);
}
''', "-I", str(ROOT / "port/runtime/abi"))

if __name__ == "__main__":
    main()
    check_publication_rollback()
