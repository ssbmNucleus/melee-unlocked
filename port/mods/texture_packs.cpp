// Dolphin-compatible texture file discovery.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "texture_packs.h"

#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <system_error>
#include <unordered_map>


namespace host::texture_packs {
namespace {
using gx::TextureFiles;
using gx::TextureSourceStats;
Log log_line;
// ---------------- pack index ----------------
// One entry per base name. Paths are kept as strings and the pixels are decoded on demand: a Melee
// HD pack can be several hundred megabytes on disk while a match only ever draws a few hundred
// textures, so prefetching the way Dolphin does (HiresTextures.cpp:279) would spend far more memory
// than the machines this port targets have.
struct Entry {
  std::vector<std::string> levels;   // levels[n] is the file for mip n, empty when absent
  int pack = 0;                      // index into State::packs, so one pack can be switched off
};

// Packs the player switched off, by name. Remembered rather than the enabled set so a pack dropped
// in later is on by default: installing one and seeing nothing change would be the wrong surprise.
std::vector<std::string> g_disabled;
constexpr const char* kLoosePackName = "(loose files)";
bool pack_enabled_default(const std::string& name) {
  for (const auto& off : g_disabled) if (off == name) return false;
  return true;
}

// One installed pack: a folder the player dropped in. Anything loose in a root counts as one
// unnamed pack, so a plain Dolphin pack still works without being moved into a subfolder.
struct Pack {
  std::string name;
  bool enabled = true;
  uint64_t files = 0;
};

struct State {
  std::filesystem::path root;
  std::unordered_map<std::string, Entry> index;
  std::vector<Pack> packs;
  std::vector<std::filesystem::path> roots;   // Load/Textures/GALE01 and TexturePacks
  int indexing_pack = 0;
  uint64_t files_indexed = 0;      // usable tex1_ PNG files
  uint64_t dds_skipped = 0;        // DDS files in the pack (not decoded yet)
  uint64_t legacy_skipped = 0;     // pre-4.0 "GALE01_<hash>_<fmt>" names
  uint64_t material_skipped = 0;   // .nrm/.mat/.bump/.spec/.lum companions
  uint64_t other_skipped = 0;
  // When the last look found nothing, and whether "no pack folder" has been said already.
  std::chrono::steady_clock::time_point last_empty_scan{};
  bool scanned_empty = false, reported_no_folder = false;
};
State g;
std::mutex catalog_mutex;

constexpr uint64_t MAX_INDEX_FILES = 500000;

std::filesystem::path exe_directory() {
#ifdef __APPLE__
  return std::filesystem::current_path();  // user-owned texture packs
#endif
  wchar_t buffer[32768];
  DWORD n = GetModuleFileNameW(nullptr, buffer, (DWORD)std::size(buffer));
  if (!n || n >= std::size(buffer)) return std::filesystem::path(".");
  return std::filesystem::path(std::wstring(buffer, n)).parent_path();
}

// Dolphin looks in Load/Textures/<GameID> and falls back to the three character region free ID
// (HiresTextures.cpp:123 GetTextureDirectory). Packs are shipped both ways, so honour both.
std::filesystem::path find_root(const std::filesystem::path& base) {
  std::error_code ec;
  std::filesystem::path full = base / "Load" / "Textures" / "GALE01";
  if (std::filesystem::is_directory(full, ec)) return full;
  std::filesystem::path region_free = base / "Load" / "Textures" / "GAL";
  if (std::filesystem::is_directory(region_free, ec)) return region_free;
  return {};
}

// Every place a pack may be installed: Dolphin's own path, so existing packs work unchanged, and a
// plain TexturePacks folder beside the game, which is where someone would think to put one.
std::vector<std::filesystem::path> find_roots(const std::filesystem::path& base) {
  std::vector<std::filesystem::path> out;
  std::error_code ec;
  if (auto dolphin = find_root(base); !dolphin.empty()) out.push_back(dolphin);
  std::filesystem::path plain = base / "TexturePacks";
  if (std::filesystem::is_directory(plain, ec)) out.push_back(plain);
  return out;
}

void index_file(const std::filesystem::path& file) {
  using Kind = gx::DolphinTextureKind;
  const auto name = gx::parse_dolphin_texture_name(file.stem().u8string(), file.extension().u8string());
  switch (name.kind) {
    case Kind::Dds: ++g.dds_skipped; return;
    case Kind::Legacy: ++g.legacy_skipped; return;
    case Kind::Material: ++g.material_skipped; return;
    case Kind::Other: ++g.other_skipped; return;
    case Kind::Image: break;
  }
  Entry& entry = g.index[name.base];
  entry.pack = g.indexing_pack;
  if (entry.levels.size() <= name.level) entry.levels.resize(name.level + 1);
  entry.levels[name.level] = file.u8string();
  ++g.files_indexed;
}

void build_index() {
  std::filesystem::path base = exe_directory();
  g.root = find_root(base);
  g.roots = find_roots(base);
  if (g.roots.empty()) {
    // Fall back to the working directory, which is not the executable's folder when the game is
    // started from a shortcut or from the launcher's own directory.
    std::error_code ec;
    std::filesystem::path cwd = std::filesystem::current_path(ec);
    if (!ec) { g.root = find_root(cwd); g.roots = find_roots(cwd); }
  }
  // Only give up when there is nowhere at all to look. This used to test the Dolphin-style
  // Load/Textures/GALE01 folder alone, so a player who put a pack in TexturePacks and had never
  // created a Load folder got no scan at all and an empty list, which is the one case the
  // TexturePacks folder exists to serve.
  if (g.roots.empty()) {
    if (!g.reported_no_folder)
      log_line("textures: no pack folder; create %s and drop a pack in it",
                (base / "TexturePacks").string().c_str());
    g.reported_no_folder = true;
    return;
  }
  std::error_code ec;
  // Each immediate subdirectory of a root is one pack, so they can be switched on and off
  // individually; anything loose in the root is gathered into a single unnamed pack so a plain
  // Dolphin pack still works exactly as it does in Dolphin.
  uint64_t seen_total = 0;
  auto scan_dir = [&](const std::filesystem::path& dir, int pack) {
    g.indexing_pack = pack;
    std::error_code walk_ec;
    std::filesystem::recursive_directory_iterator w(dir, std::filesystem::directory_options::skip_permission_denied, walk_ec);
    if (walk_ec) return;
    const uint64_t before = g.files_indexed;
    for (std::filesystem::recursive_directory_iterator end; w != end; w.increment(walk_ec)) {
      if (walk_ec) { walk_ec.clear(); continue; }
      if (++seen_total > MAX_INDEX_FILES) { log_line("textures: stopped after %llu files", (unsigned long long)MAX_INDEX_FILES); return; }
      std::error_code file_ec;
      if (!w->is_regular_file(file_ec) || file_ec) continue;
      index_file(w->path());
    }
    if (pack >= 0 && pack < (int)g.packs.size()) g.packs[(size_t)pack].files += g.files_indexed - before;
  };
  for (const auto& root : g.roots) {
    std::error_code dir_ec;
    bool loose = false;
    std::filesystem::directory_iterator top(root, std::filesystem::directory_options::skip_permission_denied, dir_ec);
    if (dir_ec) continue;
    for (std::filesystem::directory_iterator end; top != end; top.increment(dir_ec)) {
      if (dir_ec) { dir_ec.clear(); continue; }
      std::error_code kind_ec;
      if (top->is_directory(kind_ec) && !kind_ec) {
        const std::string name = top->path().filename().string();
        int index = -1;
        for (size_t k = 0; k < g.packs.size(); ++k) if (g.packs[k].name == name) index = (int)k;
        if (index < 0) { g.packs.push_back(Pack{name, pack_enabled_default(name), 0}); index = (int)g.packs.size() - 1; }
        scan_dir(top->path(), index);
      } else if (!kind_ec) {
        loose = true;
      }
    }
    if (loose) {
      int index = -1;
      for (size_t k = 0; k < g.packs.size(); ++k) if (g.packs[k].name == kLoosePackName) index = (int)k;
      if (index < 0) { g.packs.push_back(Pack{kLoosePackName, pack_enabled_default(kLoosePackName), 0}); index = (int)g.packs.size() - 1; }
      g.indexing_pack = index;
      const uint64_t before = g.files_indexed;
      std::error_code file_ec;
      std::filesystem::directory_iterator files(root, std::filesystem::directory_options::skip_permission_denied, file_ec);
      for (std::filesystem::directory_iterator end; !file_ec && files != end; files.increment(file_ec)) {
        std::error_code kind_ec;
        if (files->is_regular_file(kind_ec) && !kind_ec) index_file(files->path());
      }
      g.packs[(size_t)index].files += g.files_indexed - before;
    }
  }
  std::string where;
  for (const auto& root : g.roots) { if (!where.empty()) where += " and "; where += root.string(); }
  log_line("textures: %llu replacements in %llu files under %s",
            (unsigned long long)g.index.size(), (unsigned long long)g.files_indexed, where.c_str());
  if (g.dds_skipped)
    log_line("textures: %llu DDS files ignored (only PNG is decoded; re-save them as PNG)", (unsigned long long)g.dds_skipped);
  if (g.legacy_skipped)
    log_line("textures: %llu files use Dolphin's pre-4.0 \"GALE01_...\" names, which cannot be matched; "
              "load the pack once in Dolphin with \"Prefetch/Convert\" to rename them to tex1_...",
              (unsigned long long)g.legacy_skipped);
  if (g.material_skipped)
    log_line("textures: %llu material/normal/emissive maps ignored (colour replacement only)", (unsigned long long)g.material_skipped);
  if (g.index.empty() && g.other_skipped)
    log_line("textures: %llu files did not look like Dolphin texture names", (unsigned long long)g.other_skipped);
}

// Scanning is separate from replacing. A player who has a pack installed should see it listed
// without having to switch anything on first: the index is filenames only, and building it is a
// directory walk, not the expensive part. Decoding the PNGs is what costs, and that still happens
// only when replacement is on.
void scan_packs() {
  std::lock_guard lock(catalog_mutex);
  if (!g.index.empty() || !g.packs.empty()) return;   // already scanned this run
  // Nothing found so far. The settings panel calls this on every frame it draws the Video tab, and
  // "found nothing" used to mean "look again", so a player with no pack (nearly everyone) had the
  // folders probed at the monitor's refresh rate, on the render thread, for as long as the panel
  // was open: the game stuttered whenever the panel was up. Look again now and then instead, which
  // still picks up a pack dropped in while the panel is open.
  const auto now = std::chrono::steady_clock::now();
  if (g.scanned_empty && now - g.last_empty_scan < std::chrono::seconds(3)) return;
  g.last_empty_scan = now;
  g.scanned_empty = true;
  build_index();
}

std::vector<std::string> catalog_names() {
  auto roots = find_roots(exe_directory());
  if (roots.empty()) {
    std::error_code ec;
    auto cwd = std::filesystem::current_path(ec);
    if (!ec) roots = find_roots(cwd);
  }
  std::vector<std::string> names;
  for (const auto& root : roots) {
    std::error_code ec;
    bool loose = false;
    for (std::filesystem::directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
      std::error_code kind;
      if (it->is_directory(kind)) names.push_back(it->path().filename().u8string());
      else if (!kind) loose = true;
    }
    if (loose) names.emplace_back(kLoosePackName);
  }
  std::sort(names.begin(), names.end());
  names.erase(std::unique(names.begin(), names.end()), names.end());
  return names;
}


void apply_disabled(const std::vector<std::string>& names) {
  std::lock_guard lock(catalog_mutex);
  g_disabled = names;
  for (auto& pack : g.packs) pack.enabled = pack_enabled_default(pack.name);
}

void activate() {
  std::lock_guard lock(catalog_mutex);
  if (g.index.empty()) build_index();
}

void open_catalog_folder() {
  const std::filesystem::path folder = exe_directory() / "TexturePacks";
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  // A pack is a folder of PNGs and can be gigabytes; copying one into place would duplicate it for
  // no reason. Opening the folder lets the player move or link their own copy where it belongs.
  ShellExecuteW(nullptr, L"open", folder.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  std::lock_guard lock(catalog_mutex);
  g.packs.clear();
  g.index.clear();
  build_index();   // pick up anything already there, so the list is right the moment it opens
}

void report_catalog(const TextureSourceStats& stats) {
  std::lock_guard lock(catalog_mutex);
  log_line("textures: %llu of %llu textures the game drew had a replacement (%llu decoded, %llu failed, %llu pack entries unused)",
            (unsigned long long)stats.matched, (unsigned long long)stats.lookups, (unsigned long long)stats.decoded,
            (unsigned long long)stats.failed,
            (unsigned long long)(g.index.size() > stats.matched ? g.index.size() - stats.matched : 0));
  if (stats.mips_ignored)
    log_line("textures: %llu mip levels from the pack were not used", (unsigned long long)stats.mips_ignored);
  if (stats.lookups && !stats.matched)
    log_line("textures: nothing matched. Check that the files sit under %s and are named tex1_<w>x<h>_<hash>_<format>.png.",
              g.root.empty() ? "Load/Textures/GALE01" : g.root.string().c_str());
}

TextureFiles texture_files(const std::string& name, std::vector<std::string>* paths) {
  std::lock_guard lock(catalog_mutex);
  auto found = g.index.find(name);
  if (found == g.index.end()) return TextureFiles::Missing;
  const auto& entry = found->second;
  if (entry.pack >= 0 && entry.pack < (int)g.packs.size() && !g.packs[(size_t)entry.pack].enabled)
    return TextureFiles::Disabled;
  if (entry.levels.empty() || entry.levels[0].empty()) return TextureFiles::MissingBase;
  if (paths) *paths = entry.levels;
  return TextureFiles::Ready;
}

std::vector<std::string> indexed_keys() {
  std::lock_guard lock(catalog_mutex);
  std::vector<std::string> names;
  names.reserve(g.index.size());
  for (const auto& kv : g.index) names.push_back(kv.first);
  return names;
}

}  // namespace

gx::TextureSource source(Log log) {
  log_line = log;
  return {
      scan_packs, activate, catalog_names, apply_disabled, texture_files, indexed_keys,
      open_catalog_folder, report_catalog,
  };
}

}  // namespace host::texture_packs
