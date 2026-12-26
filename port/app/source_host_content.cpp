// Engine-backed named file publication and scoped archive loads.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "source_host_internal.h"
#include "http_client.h"
#include "mu_content_service.h"

#include <array>
#include <mutex>
#include <string_view>
#include <utility>

namespace source_port::host_internal {
namespace {

constexpr uint32_t kSlotSize = 32;   // DVD reads can pad the last transfer to 32 bytes

struct NamedFile {
  NamedFile(int32_t entry, std::string path, const uint8_t* data, uint32_t size, bool presentation = false)
      : entry(entry), path(std::move(path)), bytes(data, data + size), presentation(presentation) {}

  int32_t entry;  // Assigned once, before the match file becomes visible.
  const std::string path;
  const std::vector<uint8_t> bytes;
  const bool presentation;
  mutable std::atomic<bool> logged{false};
};
using FileLease = std::shared_ptr<const NamedFile>;

struct Slot {
  uint32_t end;
  std::weak_ptr<const NamedFile> file;
};

struct ArchiveScope {
  std::string path;
  FileLease file;
  bool refused;
};

// Aliases and scopes belong to the boot/simulation thread. Only offset lookup is shared with
// readers. Old slots and FST entries are tombstones after the last strong reference goes away.
MuContentProvider bound_provider{};
MuStagePresentationProvider stage_presentation{};
std::unordered_map<std::string, FileLease> aliases;
std::vector<ArchiveScope> scopes;
std::mutex slot_mutex;
std::map<uint32_t, Slot> slots;

struct MatchFile {
  uint64_t epoch = 0;
  uint32_t source = MU_MATCH_LOCAL;
  uint32_t slot = 0;
  MuStageIdentity identity{};
  MuStageBase base{};
  std::shared_ptr<NamedFile> file;
};

MuMatchContentProvider match_provider{};
MatchFile pending_match, active_match;
std::array<MatchFile, 2> retired_matches;
std::array<std::weak_ptr<const NamedFile>, 2> match_slots;
uint32_t next_match_slot = 0;

bool same_stage(const MuStageIdentity& a, const MuStageIdentity& b) {
  return a.base_kind == b.base_kind && std::memcmp(a.sha256, b.sha256, sizeof a.sha256) == 0;
}

bool matches_digest(const MuStageIdentity& identity, const std::vector<uint8_t>& bytes) {
  constexpr char digits[] = "0123456789abcdef";
  char expected[sizeof identity.sha256 * 2];
  for (size_t i = 0; i < sizeof identity.sha256; ++i) {
    expected[2 * i] = digits[identity.sha256[i] >> 4];
    expected[2 * i + 1] = digits[identity.sha256[i] & 15];
  }
  return host::http::sha256_hex(bytes.data(), bytes.size()) == std::string_view(expected, sizeof expected);
}

std::string content_path(std::string_view path) {
  if (!path.empty() && path.front() == '/') path.remove_prefix(1);
  if (path.empty() || path.size() > MU_NAMED_ARCHIVE_PATH_MAX) return {};
  for (size_t first = 0;;) {
    const size_t slash = path.find('/', first);
    const auto part = path.substr(first, slash == path.npos ? path.npos : slash - first);
    if (part.empty() || part == "." || part == "..") return {};
    if (slash == path.npos) break;
    first = slash + 1;
  }
  std::string normalized("/");
  for (unsigned char ch : path) {
    if (ch < 32 || ch > 126 || ch == ':' || ch == '\\') return {};
    normalized.push_back(static_cast<char>(std::tolower(ch)));
  }
  return normalized;
}

int32_t read_mounted(void*, const char* basename, uint8_t* dst, uint32_t capacity, uint32_t* size) {
  if (!size) return MU_CONTENT_INVALID;
  *size = 0;
  if (!basename || std::strchr(basename, '/') || content_path(basename).empty() || (!dst && capacity))
    return MU_CONTENT_INVALID;
  uint32_t offset = 0, length = 0;
  switch (host::disc_find_file(basename, &offset, &length)) {
    case host::DiscFileResult::Missing: return MU_CONTENT_MISSING;
    case host::DiscFileResult::ReadFailed: return MU_CONTENT_IO_ERROR;
    case host::DiscFileResult::Found: break;
  }
  *size = length;
  if (!dst || !length) return MU_CONTENT_OK;
  if (capacity < length) return MU_CONTENT_BUFFER_TOO_SMALL;
  return host::disc_read(offset, dst, length) ? MU_CONTENT_OK : MU_CONTENT_IO_ERROR;
}

int32_t mounted_owns(void*, const char* path) {
  if (!path) return 0;
  const auto found = g_paths.find(content_path(path));
  if (found == g_paths.end() || found->second <= 0) return 0;
  const size_t index = static_cast<size_t>(found->second);
  if (index >= g_fst.size() || index >= g_fst_raw.size() / 12 ||
      index >= be32(g_fst_raw.data() + 8) || g_fst[index].dir) return 0;
  const uint8_t* entry = g_fst_raw.data() + index * 12;
  return entry[0] == 0 && g_fst[index].offset == be32(entry + 4);
}

int32_t publish_alias(const char* path, const uint8_t* data, uint32_t size, bool presentation) {
  if (!bound_provider.refresh || !path || (data == nullptr) != (size == 0))
    return MU_CONTENT_INVALID;
  auto name = content_path(path);
  if (name.empty()) return MU_CONTENT_INVALID;
  if (!data) {
    aliases.erase(name);
    return MU_CONTENT_OK;
  }

  const uint64_t span = (uint64_t(size) + kSlotSize - 1) & ~(uint64_t(kSlotSize) - 1);
  const uint32_t start = g_named_content_next;
  if (span > kNamedContentEnd - start) {
    if (!presentation) aliases.insert_or_assign(name, FileLease{});  // scoped refusals still own the path
    host::log("named content: cannot load %s (%u bytes): no space for another named file", name.c_str(), size);
    return MU_CONTENT_NO_SPACE;
  }
  const auto entry = static_cast<int32_t>(g_fst.size());
  const auto file = std::make_shared<const NamedFile>(entry, std::move(name), data, size, presentation);
  {
    std::lock_guard<std::mutex> lock(slot_mutex);
    const auto slot = slots.emplace(start, Slot{start + static_cast<uint32_t>(span), file}).first;
    try {
      g_fst.push_back({start, size, false});
      aliases.insert_or_assign(file->path, file);
    } catch (...) {
      if (g_fst.size() > static_cast<size_t>(entry)) g_fst.pop_back();
      slots.erase(slot);
      throw;
    }
  }
  g_named_content_next += static_cast<uint32_t>(span);
  host::log("named content: %s opens entry %d (%u bytes at %08X)", file->path.c_str(), entry, size, start);
  return MU_CONTENT_OK;
}

int32_t set_override(void*, const char* path, const uint8_t* data, uint32_t size) {
  return publish_alias(path, data, size, false);
}

int32_t set_presentation(void*, const char* path, const uint8_t* data, uint32_t size) {
  return publish_alias(path, data, size, true);
}

int32_t read_presentation_base(void* ctx, const char* path, uint8_t* dst, uint32_t capacity, uint32_t* size) {
  if (!size || !path || (!dst && capacity)) return MU_CONTENT_INVALID;
  const auto name = content_path(path);
  *size = 0;
  if (name.size() < 2 || name.find('/', 1) != name.npos) return MU_CONTENT_INVALID;
  const auto found = g_paths.find(name);
  if (found == g_paths.end() || found->second <= 0 || size_t(found->second) >= g_fst.size() ||
      g_fst[found->second].dir) return MU_CONTENT_MISSING;
  const FstFile& entry = g_fst[found->second];
  for (const auto& file : g_system_files) {
    if (entry.offset != file.start || name != file.path) continue;
    *size = static_cast<uint32_t>(file.data.size());
    if (!dst) return MU_CONTENT_OK;
    if (capacity < *size) return MU_CONTENT_BUFFER_TOO_SMALL;
    std::memcpy(dst, file.data.data(), *size);
    return MU_CONTENT_OK;
  }
  return mounted_owns(ctx, path) ? read_mounted(ctx, name.c_str() + 1, dst, capacity, size) : MU_CONTENT_MISSING;
}

void log_line(void*, const char* line) {
  if (line) host::log("%s", line);
}

int32_t visit_file_paths(void*, uint32_t view, MuFilePathVisitor visit, void* user) {
  if (!visit || (view != MU_FILE_PATH_RAW && view != MU_FILE_PATH_MOUNTED)) return MU_CONTENT_INVALID;
  if (view == MU_FILE_PATH_RAW)
    return host::disc_visit_paths(visit, user) ? MU_CONTENT_OK : MU_CONTENT_IO_ERROR;

  for (const auto& [path, index] : g_paths) {
    if (index <= 0 || static_cast<size_t>(index) >= g_fst.size() || g_fst[index].dir) continue;
    if (!visit(user, path.c_str(), g_fst[index].offset)) break;

  }
  return MU_CONTENT_OK;
}

const MuContentServices content_services{
    nullptr, read_mounted, mounted_owns, set_override, log_line, visit_file_paths, read_presentation_base, set_presentation
};

// Return a read lease under the lock, including the original slot extent for a padded read. A
// tombstone still claims its range so a stale offset fails instead of falling through to disc.
struct NamedRead {
  uint32_t start = 0, end = 0;
  FileLease file;

  bool copy(uint32_t offset, void* dst, uint32_t size) const {
    const uint32_t at = offset - start;
    if (!file || at >= file->bytes.size() || size > end - offset || (!dst && size)) return false;
    if (size) {
      const uint32_t have = std::min(size, static_cast<uint32_t>(file->bytes.size()) - at);
      std::memcpy(dst, file->bytes.data() + at, have);
      std::memset(static_cast<uint8_t*>(dst) + have, 0, size - have);
    }
    if (!file->logged.exchange(true, std::memory_order_relaxed))
      host::log("named content: read %s (entry %d, %08X+%X)", file->path.c_str(), file->entry, offset, size);
    return true;
  }
};

NamedRead named_read_at(uint32_t offset) {
  if (offset < kNamedContentBase || offset >= kNamedContentEnd) return {};
  std::lock_guard<std::mutex> lock(slot_mutex);
  auto after = slots.upper_bound(offset);
  if (after == slots.begin()) return {};
  const auto& [start, slot] = *--after;
  if (offset >= slot.end) return {};
  return {start, slot.end, slot.file.lock()};
}

}  // namespace

int32_t match_named_entry(const std::string& path) {
  return active_match.file && active_match.file->path == path ? active_match.file->entry : -1;
}

int32_t active_match_entry() {
  return active_match.file ? active_match.file->entry : -1;
}

bool read_match_content(int32_t entry, uint32_t offset, void* dst, uint32_t size, bool* ok) {
  if (offset < kMatchContentBase || offset >= kMatchContentBase + 2 * kMatchContentSlot) return false;
  const uint32_t slot = (offset - kMatchContentBase) / kMatchContentSlot;
  const uint32_t start = kMatchContentBase + slot * kMatchContentSlot;
  const auto file = [&] {
    std::lock_guard<std::mutex> lock(slot_mutex);
    auto candidate = match_slots[slot].lock();
    return candidate && entry > 0 && candidate->entry == entry ? candidate : FileLease{};
  }();
  *ok = file && NamedRead{start, start + kMatchContentSlot, file}.copy(offset, dst, size);
  return true;
}

uint32_t named_content_flags(uint32_t event) {
  uint32_t flags = 0;
  if (host::gameplay::vanilla_only()) flags |= MU_CONTENT_VANILLA_ONLY;
  if (host::options.vanilla_game) flags |= MU_CONTENT_VANILLA_GAME;
  if (g_replaying || (event == MU_CONTENT_BOOT && g_replay)) flags |= MU_CONTENT_REPLAY;
  if (g_online_test_mode >= 0) flags |= MU_CONTENT_ONLINE_TEST;
  if (host::cosmetics::online_active()) flags |= MU_CONTENT_ONLINE_ACTIVE;
  return flags;
}

void refresh_named_content(uint32_t event, const char* path) {
  if (bound_provider.refresh) bound_provider.refresh(bound_provider.ctx, event, named_content_flags(event), path);
}

int32_t named_archive_scope_command(const uint8_t* payload, uint32_t size, uint32_t* response_size) {
  if (!payload || size < 2 || size > 1 + MU_NAMED_ARCHIVE_PATH_MAX ||
      payload[0] > MU_NAMED_ARCHIVE_END) return -2;
  auto path = content_path({reinterpret_cast<const char*>(payload + 1), size - 1});
  if (path.empty()) return -2;
  const bool trace = trace_archive_path(path);
  if (response_size) *response_size = 0;
  if (payload[0] == MU_NAMED_ARCHIVE_END) {
    if (trace) host::log("archive trace: end %s", path.c_str());
    if (scopes.empty()) return 0;
    if (scopes.back().path != path) return -2;
    scopes.pop_back();
    return 0;
  }
  if (trace) host::log("archive trace: begin %s online=%d replay=%d", path.c_str(),
                        (int)host::cosmetics::online_active(), (int)g_replaying);
  if (!bound_provider.refresh && scopes.empty()) return 0;

  refresh_named_content(MU_CONTENT_BEFORE_OPEN, path.c_str());
  const auto found = aliases.find(path);
  // Keep the same answer through the size probe, its close, and all the queued reopens.
  scopes.push_back({std::move(path), found == aliases.end() ? FileLease{} : found->second,
                    found != aliases.end() && !found->second});
  return 0;
}

std::optional<int32_t> scoped_named_entry(const std::string& path) {
  for (auto scope = scopes.rbegin(); scope != scopes.rend(); ++scope) {
    if (scope->path != path) continue;
    if (scope->refused) return -1;
    if (scope->file) return scope->file->entry;
    return std::nullopt;
  }
  const auto alias = aliases.find(path);
  if (alias != aliases.end() && !alias->second) return -1;
  if (alias != aliases.end() && alias->second->presentation &&
      !(named_content_flags(MU_CONTENT_BEFORE_OPEN) & (MU_CONTENT_VANILLA_ONLY | MU_CONTENT_VANILLA_GAME | MU_CONTENT_REPLAY)))
    return alias->second->entry;
  return std::nullopt;
}

bool named_content_file_available(uint32_t offset) {
  const auto read = named_read_at(offset);
  return !read.end || read.file != nullptr;
}

bool read_named_content(uint32_t offset, void* dst, uint32_t size, bool* ok) {
  if (offset < kNamedContentBase || offset >= kNamedContentEnd) return false;
  const auto read = named_read_at(offset);
  *ok = read.end && read.copy(offset, dst, size);
  return true;
}

bool match_provider_bound() {
  return match_provider.stage_base != nullptr;
}

void end_named_content_session() {
  mu_content_bind(nullptr);
  mu_content_bind_match(nullptr);
  mu_content_bind_stage_presentation(nullptr);
  scopes.clear();
}

}  // namespace source_port::host_internal

const MuContentServices* mu_content_services() {
  return &source_port::host_internal::content_services;
}

void mu_content_bind(const MuContentProvider* provider) {
  using namespace source_port::host_internal;
  bound_provider = provider ? *provider : MuContentProvider{};
  aliases.clear();
}

void mu_content_bind_stage_presentation(const MuStagePresentationProvider* provider) {
  source_port::host_internal::stage_presentation = provider ? *provider : MuStagePresentationProvider{};
}

int32_t mu_content_prepare_stage_presentation(const char* stage_path) {
  const auto prepare = source_port::host_internal::stage_presentation.prepare;
  return prepare ? prepare(stage_path) : 0;
}

int32_t mu_content_cycle_stage_presentation(const char* stage_path, int32_t direction) {
  const auto cycle = source_port::host_internal::stage_presentation.cycle;
  if (!cycle) return MU_STAGE_VARIANT_UNHANDLED;
  if (!*stage_path) return MU_STAGE_VARIANT_NO_FILE;
  return cycle(stage_path, direction) ? MU_STAGE_VARIANT_CHANGED : MU_STAGE_VARIANT_UNCHANGED;
}

void mu_content_refresh_stage_presentation(const char* stage_path) {
  const auto refresh = source_port::host_internal::stage_presentation.refresh;
  if (refresh) refresh(stage_path);
}

void mu_content_bind_match(const MuMatchContentProvider* provider) {
  using namespace source_port::host_internal;
  {
    std::lock_guard<std::mutex> lock(slot_mutex);
    match_provider = provider ? *provider : MuMatchContentProvider{};
  }
  pending_match = {};
  active_match = {};
  retired_matches = {};
}

int32_t mu_content_match_enabled(uint32_t source, uint32_t flags, int32_t online_mode) {
  using namespace source_port::host_internal;
  MuMatchContentProvider provider;
  {
    std::lock_guard<std::mutex> lock(slot_mutex);
    provider = match_provider;
  }
  return provider.enabled ? provider.enabled(provider.ctx, source, flags, online_mode) : 0;
}

uint32_t mu_content_list_stages(MuStageIdentity* out, uint32_t capacity) {
  using namespace source_port::host_internal;
  MuMatchContentProvider provider;
  {
    std::lock_guard<std::mutex> lock(slot_mutex);
    provider = match_provider;
  }
  return out && capacity && provider.list_stages ? provider.list_stages(provider.ctx, out, capacity) : 0;
}

int32_t mu_content_stage_base(const char* path, uint8_t kind, MuStageBase* out) {
  using namespace source_port::host_internal;
  return out && match_provider.stage_base ?
      match_provider.stage_base(match_provider.ctx, path, kind, out) : MU_CONTENT_MISSING;
}

void mu_content_clear_stage_selection() {
  using namespace source_port::host_internal;
  if (match_provider.clear_selection) match_provider.clear_selection(match_provider.ctx);
}

int32_t mu_content_stage_select(const uint8_t* in, uint32_t in_size, uint8_t* out,
                               uint32_t capacity, uint32_t* out_size) {
  using namespace source_port::host_internal;
  if (!in || !in_size || !out || !capacity || !out_size) return MU_CONTENT_INVALID;
  if (match_provider.stage_select)
    return match_provider.stage_select(match_provider.ctx, in, in_size, out, capacity, out_size);
  out[0] = 0;
  *out_size = 1;
  return MU_CONTENT_OK;
}

int32_t mu_content_prepare_match(uint64_t epoch, const MuMatchContentRequest* request) {
  using namespace source_port::host_internal;
  if (!epoch || !request || request->source > MU_MATCH_REPLAY || request->base_kind > UINT8_MAX)
    return MU_CONTENT_INVALID;
  const bool required = request->source != MU_MATCH_LOCAL;
  if (required && request->required_stage.base_kind != request->base_kind) return MU_CONTENT_INVALID;
  if (active_match.epoch == epoch) return MU_CONTENT_INVALID;
  if (pending_match.epoch == epoch && pending_match.source == request->source &&
      pending_match.base.kind == request->base_kind &&
      (!required || same_stage(pending_match.identity, request->required_stage))) return MU_CONTENT_OK;
  pending_match = {};
  if (!match_provider.prepare || !mu_content_match_enabled(request->source, request->flags, request->online_mode))
    return MU_CONTENT_MISSING;

  MuMatchStage stage{};
  const int32_t result = match_provider.prepare(match_provider.ctx, request, &stage);
  if (result != MU_CONTENT_OK) return result;
  const auto release = [callback = stage.release](void* value) { if (callback) callback(value); };
  const std::unique_ptr<void, decltype(release)> lease(stage.lease, release);
  const char* end = static_cast<const char*>(std::memchr(stage.base.path, 0, sizeof stage.base.path));
  if (!end || stage.base.kind != request->base_kind || stage.identity.base_kind != stage.base.kind ||
      !stage.bytes || !stage.size || stage.size > kMatchContentSlot ||
      (required && !same_stage(stage.identity, request->required_stage))) return MU_CONTENT_INVALID;
  auto path = content_path({stage.base.path, static_cast<size_t>(end - stage.base.path)});
  if (path.empty()) return MU_CONTENT_INVALID;
  auto file = std::make_shared<NamedFile>(-1, std::move(path), stage.bytes, stage.size);
  if (!matches_digest(stage.identity, file->bytes)) return MU_CONTENT_INVALID;
  stage.identity.name[sizeof stage.identity.name - 1] = '\0';

  std::lock_guard<std::mutex> lock(slot_mutex);
  for (uint32_t i = 0; i < match_slots.size(); ++i) {
    const uint32_t slot = (next_match_slot + i) % static_cast<uint32_t>(match_slots.size());
    if (!match_slots[slot].expired()) continue;
    pending_match = {epoch, request->source, slot, stage.identity, stage.base, std::move(file)};
    match_slots[slot] = pending_match.file;
    return MU_CONTENT_OK;
  }
  return MU_CONTENT_NO_SPACE;
}

int32_t mu_content_begin_match(uint64_t epoch, uint16_t base_kind, const char* base_path,
                               uint32_t* lookup_changed) {
  using namespace source_port::host_internal;
  if (lookup_changed) *lookup_changed = 0;
  if (!epoch || !base_path) return MU_CONTENT_INVALID;
  const auto path = content_path(base_path);
  if (path.empty()) return MU_CONTENT_INVALID;
  if (active_match.file)
    return active_match.epoch == epoch && active_match.base.kind == base_kind &&
           active_match.file->path == path ? MU_CONTENT_OK : MU_CONTENT_INVALID;
  if (pending_match.epoch != epoch) return MU_CONTENT_MISSING;
  if (pending_match.base.kind != base_kind || pending_match.file->path != path) return MU_CONTENT_INVALID;
  const uint32_t slot = pending_match.slot;
  auto& file = *pending_match.file;
  const uint32_t start = kMatchContentBase + slot * kMatchContentSlot;
  const auto entry = static_cast<int32_t>(g_fst.size());
  g_fst.push_back({start, static_cast<uint32_t>(file.bytes.size()), false, 0, true});
  {
    std::lock_guard<std::mutex> lock(slot_mutex);
    file.entry = entry;
  }
  active_match = std::exchange(pending_match, {});
  next_match_slot = (slot + 1) % static_cast<uint32_t>(match_slots.size());
  if (lookup_changed) *lookup_changed = 1;
  return MU_CONTENT_OK;
}

uint32_t mu_content_end_match(uint64_t epoch) {
  using namespace source_port::host_internal;
  if (!epoch) return 0;
  if (pending_match.epoch == epoch) pending_match = {};
  if (active_match.epoch != epoch) return 0;
  retired_matches[active_match.slot] = std::exchange(active_match, {});
  return 1;
}

void mu_content_drain_match(uint64_t epoch) {
  using namespace source_port::host_internal;
  if (!epoch) return;
  for (auto& retired : retired_matches) {
    if (retired.epoch == epoch) retired = {};
  }
}

int32_t mu_content_match_stage(MuStageIdentity* out, MuStageBase* base) {
  using namespace source_port::host_internal;
  if (!active_match.file) return MU_CONTENT_MISSING;
  if (out) *out = active_match.identity;
  if (base) *base = active_match.base;
  return MU_CONTENT_OK;
}
