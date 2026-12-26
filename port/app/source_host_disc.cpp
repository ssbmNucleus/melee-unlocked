// Source Port host: the disc. The filesystem table, Slippi's system files (--slippi-menus), entry
// numbers and reads in every range the host serves, the music packs and the jukebox's songs.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_state_observers.h"
#include "source_host_internal.h"
#include "../runtime/abi/mu_stage_limits.h"
#include "http_client.h"

namespace source_port {
namespace host_internal {

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

bool read_fst() {
  uint8_t header[0x440];
  if (!host::disc_read(0, header, sizeof header)) return false;
  const uint32_t fst_offset = be32(header + 0x424), fst_size = be32(header + 0x428);
  // A trimmed, compressed or damaged image can have no usable table here: refuse it plainly instead
  // of reading an empty buffer (a 0.8.5 player's disc crashed at startup this way).
  if (fst_size < 12 || fst_size > (16u << 20)) return false;
  std::vector<uint8_t> fst(fst_size);
  if (!host::disc_read(fst_offset, fst.data(), fst_size)) return false;
  const uint32_t count = be32(fst.data() + 8);
  if (count < 1 || (uint64_t)count * 12 > fst_size) return false;
  const char* names = (const char*)fst.data() + count * 12;
  g_fst_raw = fst;
  g_fst.assign(count, FstFile{});
  std::vector<std::pair<uint32_t, std::string>> dirs{{count, ""}};   // (end entry, path) of open directories
  for (uint32_t i = 1; i < count; ++i) {
    while (dirs.size() > 1 && i >= dirs.back().first) dirs.pop_back();
    const uint8_t* e = fst.data() + i * 12;
    const uint32_t name_at = count * 12 + (be32(e) & 0xFFFFFFu);
    if (name_at >= fst_size) return false;
    std::string name(names + (be32(e) & 0xFFFFFFu), strnlen(names + (be32(e) & 0xFFFFFFu), fst_size - name_at));
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
    const std::string full = dirs.back().second + "/" + name;
    const bool stadium_form = !e[0] && host::cosmetics::stadium_form_index(full) >= 0;
    g_fst[i] = {be32(e + 4), be32(e + 8), e[0] != 0, stadium_form ? i : 0};
    // The packaged Training Mode CE data owns the TM/ paths.
    if (full != "/tm" && full.rfind("/tm/", 0) != 0) g_paths[full] = (int32_t)i;
    if (e[0]) dirs.push_back({be32(e + 8), full});
  }
  // The boot loader left the disc header at the start of MEM1, then the OS globals. The native game
  // reads those words as ordinary integers, so they are in host byte order.
  std::memcpy((void*)MEM1_BASE, header, 0x20);
  auto low = [](uint32_t offset, uint32_t value) { std::memcpy((void*)(MEM1_BASE + offset), &value, 4); };
  low(0x28, 24u << 20);      // physical memory size
  low(0xCC, 0);              // TV mode: NTSC
  low(0xF0, 24u << 20);      // simulated memory size
  low(0xF8, 162000000u);     // bus clock
  low(0xFC, 486000000u);     // core clock
  return true;
}

// ---- Slippi system files (--slippi-menus) ----
// The online menus read Slippi's patched menu files (online rows, descriptions, frozen Stadium name,
// connect-code text) and its CSS file. The game uses the ordinary disc path and registers the files
// built at boot by slippi_host.cpp. They have their own offset range and never count as
// mod assets. Any failure turns the menus off for the run instead of mixing vanilla and patched.
const char* const kSystemFileNames[] = {
  "MnMaAll.usd", "MnMaAll.dat", "SdMenu.usd", "SdMenu.dat", "MnSlMap.usd", "MnSlMap.dat",
  "SdSlChr.usd", "SdSlChr.dat", "MnExtAll.usd", "MnExtAll.dat", "slpCSS.dat", "GameSetup_gui.dat",
  "SlippiCSS_gui.dat",
};
// Slippi 3.7.0's name for slpCSS.dat, built from links into the player's disc (slippi_host.cpp). The
// native CSS asks for it first and falls back to slpCSS.dat, so when it cannot be built (a disc that
// lacks what it links to) it is left out rather than turning the menus off.
bool optional_system_file(const char* name) { return std::strcmp(name, "SlippiCSS_gui.dat") == 0; }

uint32_t fnv1a(const uint8_t* p, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; }
  return h;
}

static bool publish_system_file(const SystemFile& file) {
  auto found = g_paths.find(file.path);
  if (found != g_paths.end()) {
    if (g_fst[found->second].dir) return false;
  } else {
    found = g_paths.emplace(file.path, (int32_t)g_fst.size()).first;
    g_fst.push_back({});
  }
  g_fst[found->second] = {file.start, (uint32_t)file.data.size(), false};
  return true;
}

void load_system_files(const char* forced_off_by, bool stage_pages) {
  uint32_t next = kSystemFileBase;
  if (stage_pages) {
    auto data = slippi::system_game_file("MuStagePages.dat");
    if (!data.empty() && data.size() <= 0x10000u) {
      SystemFile file{"/mustagepages.dat", next, std::move(data)};
      if (publish_system_file(file)) {
        g_system_files.push_back(std::move(file));
        next += 0x10000u;
      }
    }
  }
  if (!g_slippi_menus_requested) { host::log("slippi menus: off (--slippi-menus off)"); return; }
  if (forced_off_by) { host::log("slippi menus: off (%s)", forced_off_by); return; }
  std::vector<SystemFile> files;
  for (const char* name : kSystemFileNames) {
    std::string path = std::string("/") + name;
    std::transform(path.begin(), path.end(), path.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
    std::vector<uint8_t> data = slippi::system_game_file(name);
    if (data.empty() && optional_system_file(name)) { host::log("slippi menus: %s left out (cannot build it)", name); continue; }
    if (data.empty()) { host::log("slippi menus: off (cannot build %s)", name); return; }
    const uint32_t size = (uint32_t)data.size();
    if (uint64_t(next) + size > kNamedContentBase) { host::log("slippi menus: off (system files exceed their range)"); return; }
    files.push_back({path, next, std::move(data)});
    next += (size + 0xFFFFu) & ~0xFFFFu;
  }
  uint32_t replaced = 0, added = 0;
  for (auto& f : files) {
    const bool exists = g_paths.count(f.path) != 0;
    if (!publish_system_file(f)) { host::log("slippi menus: %s is a disc directory", f.path.c_str()); continue; }
    exists ? ++replaced : ++added;
    host::log("slippi menus: %s %u bytes fnv1a %08X", f.path.c_str(), (uint32_t)f.data.size(),
              fnv1a(f.data.data(), f.data.size()));
    g_system_files.push_back(std::move(f));
  }
  g_slippi_menus = true;
  host::log("slippi menus: on, %u system files replaced, %u added", replaced, added);
}

// Serves a read inside the system-file range; false when the offset is outside it.
bool read_system_file(uint32_t offset, void* dst, uint32_t size, bool* ok) {
  if (offset < kSystemFileBase || offset >= kNamedContentBase || g_system_files.empty()) return false;
  for (auto& f : g_system_files) {
    if (offset < f.start || offset >= f.start + (uint32_t)f.data.size()) continue;
    // The game reads in 32-byte-rounded chunks, so the last read runs a few bytes past the end,
    // into padding on a real disc. Serve that padding as zeros, up to the file's 64 KB slot.
    const uint32_t at = offset - f.start;
    const uint32_t slot = ((uint32_t)f.data.size() + 0xFFFFu) & ~0xFFFFu;
    *ok = size <= slot - at;
    if (*ok) {
      const auto& bytes = f.data;
      const uint32_t have = std::min<uint32_t>(size, (uint32_t)bytes.size() - at);
      std::memcpy(dst, bytes.data() + at, have);
      std::memset((uint8_t*)dst + have, 0, size - have);
    }
    return true;
  }
  *ok = false;
  return true;
}

int32_t resolve_disc_entrynum(const std::string& p);

namespace {
struct ArchiveTrace {
  int32_t entry;
  uint32_t start, length;
};
std::vector<ArchiveTrace> archive_trace;
}

bool trace_archive_path(std::string_view path) {
  static const char* const value = host::test_env::automated_getenv("MELEE_TEST_TRACE_ARCHIVES");
  if (!value) return false;
  std::string_view paths(value);
  while (!paths.empty()) {
    const auto comma = paths.find(',');
    if (paths.substr(0, comma) == path) return true;
    if (comma == paths.npos) break;
    paths.remove_prefix(comma + 1);
  }
  return false;
}

int32_t h_disc_entrynum(const char* path) {
  std::string p = path ? path : "";
  std::transform(p.begin(), p.end(), p.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
  if (p.empty() || p[0] != '/') p = "/" + p;
  const int32_t opened = resolve_disc_entrynum(p);
  if (trace_archive_path(p) && opened > 0 && (size_t)opened < g_fst.size()) {
    const auto& file = g_fst[opened];
    if (std::none_of(archive_trace.begin(), archive_trace.end(),
                     [opened](const ArchiveTrace& trace) { return trace.entry == opened; }))
      archive_trace.push_back({opened, file.offset, file.length});
    host::log("archive trace: lookup %s %d %08X %u", p.c_str(), opened, file.offset, file.length);
  }
  return opened;
}
int32_t resolve_disc_entrynum(const std::string& p) {
  if (const auto entry = scoped_named_entry(p)) return *entry;
  if (const int32_t entry = match_named_entry(p); entry >= 0) return entry;
  auto it = g_paths.find(p);
  if (it != g_paths.end() && !g_cosmetic_alias.empty()) {
    const auto alias = g_cosmetic_alias.find(it->second);
    if (alias != g_cosmetic_alias.end() && host::cosmetics::online_active()) {
      const bool form = alias->second >= 0 && (size_t)alias->second < g_fst.size() &&
                        g_fst[(size_t)alias->second].offset >= kCosmeticBase;
      host::log("cosmetics: %s opened as %s (online rule)", p.c_str(), form ? "its online form" : "the disc's copy");
      return alias->second;
    }
  }
  static const bool trace = host::test_env::getenv("MELEE_TRACE_DISC_OPEN") != nullptr;
  if (trace) host::log("disc: open %s -> %d at %08X", p.c_str(), it == g_paths.end() ? -1 : it->second,
                       it == g_paths.end() ? 0u : g_fst[it->second].offset);
  return it == g_paths.end() ? -1 : it->second;
}
int32_t h_disc_file(int32_t entrynum, uint32_t* start, uint32_t* length) {
  if (entrynum <= 0 || entrynum >= (int32_t)g_fst.size() || g_fst[entrynum].dir) return 0;
  const FstFile& file = g_fst[entrynum];
  if (file.match_content && entrynum != active_match_entry()) return 0;
  if (!named_content_file_available(file.offset)) return 0;
  *start = file.offset;
  *length = file.length;
  // DVDFastOpen gets the offset and length here even when the game cached the entry number.
  if (file.stadium_original && file.length > MU_STADIUM_FORM_CAPACITY) {
    const uint8_t* fst = g_fst_raw.data();
    const uint8_t* entry = fst + file.stadium_original * 12;
    const size_t name_at = be32(fst + 8) * 12 + (be32(entry) & 0xFFFFFFu);
    const char* name = reinterpret_cast<const char*>(fst + name_at);
    const int name_length = (int)strnlen(name, g_fst_raw.size() - name_at);
    const uint32_t original_length = be32(entry + 8);
    if (original_length > MU_STADIUM_FORM_CAPACITY) {
      host::log("disc: %.*s exceeds the Stadium transformation buffer (2 MiB), including the disc's copy", name_length, name);
      return 0;
    }
    host::log("disc: %.*s (%u bytes) exceeds the Stadium transformation buffer (2 MiB); using the original",
              name_length, name, file.length);
    *start = be32(entry + 4);
    *length = original_length;
  }
  return 1;
}
// The jukebox uses the same mounted file providers as the game.
bool jukebox_disc_read(uint32_t offset, void* dst, uint32_t size) {
  bool ok = false;
  if (!read_cosmetic(offset, dst, size, &ok) &&
      !read_roster_file(offset, dst, size, &ok) && !read_training_file(offset, dst, size, &ok) &&
      !read_match_content(-1, offset, dst, size, &ok) && !read_named_content(offset, dst, size, &ok) &&
      !read_system_file(offset, dst, size, &ok))
    ok = host::disc_read(offset, dst, size);
  return ok;
}
void h_disc_read_file(int32_t entry, uint32_t offset, void* dst, uint32_t size, MuDiscDone done, void* user) {
  bool ok = false;
  const auto began = std::chrono::steady_clock::now();
  if (entry > 0 && static_cast<size_t>(entry) < g_fst.size() && g_fst[entry].match_content) {
    read_match_content(entry, offset, dst, size, &ok);
  } else if (!read_cosmetic(offset, dst, size, &ok) &&
      !read_roster_file(offset, dst, size, &ok) && !read_training_file(offset, dst, size, &ok) &&
      !read_match_content(-1, offset, dst, size, &ok) && !read_named_content(offset, dst, size, &ok) &&
      !read_system_file(offset, dst, size, &ok))
    ok = host::disc_read(offset, dst, size);
  if (!ok) host::log("disc: read %08X+%X failed", offset, size);
  // Reads are synchronous on the simulation thread: a slow one is a hitch the player feels. Logged
  // (at most 50 times) so a report of stutter can be matched against the disc.
  {
    static int slow_logged = 0;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    if (ms > 4.0 && slow_logged < 50) {
      ++slow_logged;
      uint32_t major = 0, minor = 0, match_frame = 0;
      host::current_scene(&major, &minor, &match_frame);
      host::log("disc: slow read %.1f ms (%08X+%X, scene %02X/%02X)", ms, offset, size, major, minor);
    }
  }
  note_disc_load(dst, size, offset);
  host::g_disc_reads.fetch_add(1, std::memory_order_relaxed);
  host::g_disc_bytes.fetch_add(size, std::memory_order_relaxed);
  for (const auto& trace : archive_trace) {
    if (entry > 0 && trace.entry != entry && g_fst[trace.entry].match_content) continue;
    if (offset < trace.start || offset - trace.start >= trace.length) continue;
    const auto digest = ok ? host::http::sha256_hex(dst, size) : std::string("-");
    host::log("archive trace: copy %d %08X %u %s", trace.entry, offset, size, digest.c_str());
    break;
  }
  done(ok ? (int32_t)size : -1, user);   // the game queues it and runs it as the drive interrupt
}
void h_disc_read(uint32_t offset, void* dst, uint32_t size, MuDiscDone done, void* user) {
  h_disc_read_file(-1, offset, dst, size, done, user);
}
int32_t h_disc_status() { return 0; }
uint32_t h_disc_id(void* out, uint32_t size) { const uint32_t n = std::min<uint32_t>(size, 0x20); std::memcpy(out, (void*)MEM1_BASE, n); return n; }

// MU_CMD_MUSIC_PLAY, from h_slippi_command (source_host.cpp).
bool music_play_command(const uint8_t* p) {
  slippi::jukebox::start_song(read_be32(p), read_be32(p + 4));
  return true;
}

}  // namespace host_internal
}  // namespace source_port
