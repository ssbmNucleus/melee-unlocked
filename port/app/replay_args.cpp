// The replay arguments: the -i communication file reader, .slpz to .slp for --replay, the
// --compress-replays worker (moved out of main.cpp unchanged), and the removal of unfinished replays left behind.
// SPDX-License-Identifier: GPL-2.0-or-later
#define NOMINMAX
#include "replay_args.h"
#include <windows.h>
#include "host_log.h"
#include "replay_control.h"
#include "replay_slpz.h"
#include "test_env.h"
#include "user_data.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
// --replay with a .slpz (the slpz tool's compressed replays, port/app/replay_slpz.h): every reader
// here takes a .slp, so it is decompressed once into a scratch file and that is played. The online
// trace beside the original ("<replay>.trace", for "as experienced") is kept by naming it.
// -i <file>: a Slippi communication file (Slippi's COMM_SPEC, as slp2mp4 and Dolphin take it): the replay
// to play is its "replay", or the first "path" of its "queue". Read by hand (two string fields), so the
// argument parser needs no JSON library. Empty when the file names none.
std::string comm_file_replay(const std::string& file) {
  std::ifstream f(std::filesystem::u8path(file), std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  auto field = [&](const char* key, size_t from) -> std::string {
    const std::string k = std::string("\"") + key + "\"";
    size_t at = text.find(k, from);
    if (at == std::string::npos) return {};
    at = text.find(':', at + k.size());
    if (at == std::string::npos) return {};
    at = text.find('"', at);
    if (at == std::string::npos) return {};
    std::string out;
    for (size_t i = at + 1; i < text.size() && text[i] != '"'; ++i) {
      if (text[i] == '\\' && i + 1 < text.size()) { ++i; out += text[i] == 'n' ? '\n' : text[i]; }
      else out += text[i];
    }
    return out;
  };
  std::string replay = field("replay", 0);
  if (replay.empty()) { const size_t queue = text.find("\"queue\""); if (queue != std::string::npos) replay = field("path", queue); }
  if (replay.empty()) std::fprintf(stderr, "-i %s names no replay (\"replay\" or a \"queue\" entry's \"path\")\n", file.c_str());
  return replay;
}

std::string playable_replay(const std::string& path) {
  namespace fs = std::filesystem;
  host::user_data::require_agent_path(fs::u8path(path), "the replay path");
  std::vector<uint8_t> head(24);
  {
    std::ifstream f(fs::u8path(path), std::ios::binary);
    if (!f.read((char*)head.data(), (std::streamsize)head.size())) return path;
  }
  if (!slpz::is_slpz(head.data(), head.size())) return path;
  std::vector<uint8_t> slp;
  if (!slpz::read_replay(path, slp)) {
    std::fprintf(stderr, "replay: %s is a damaged .slpz\n", path.c_str());
    return path;
  }
  std::error_code ec;
  const fs::path dir = host::test_env::agent_copy() ? host::user_data::agent_dir() / "slpz"
                                                 : fs::temp_directory_path(ec) / "MeleeUnlocked" / "slpz";
  fs::path out = dir / fs::u8path(path).filename();
  out.replace_extension(".slp");
  host::user_data::require_agent_path(out, "the unpacked replay output");
  fs::create_directories(dir, ec);
  {
    std::ofstream f(out, std::ios::binary | std::ios::trunc);
    f.write((const char*)slp.data(), (std::streamsize)slp.size());
    if (!f) return path;
  }
  fs::path trace = fs::u8path(path);
  trace.replace_extension(".trace");
  host::user_data::require_agent_path(trace, "the replay trace");
  if (fs::exists(trace, ec)) replay_control::set_trace_file(trace.u8string());
  return out.u8string();
}

// "Save replays compressed" (--compress-replays, which a launcher passes for it): replays of
// earlier sessions are turned into .slpz (port/app/replay_slpz.h), 8 to 12 times smaller, once the game has
// started, on one idle thread. Each is checked to read back as the same bytes before its .slp goes;
// unfinished recordings and any .slp another program still writes stay .slp (slpz::compress_file).
// Never this session's: the match report, a launcher and Slippi's tools read a new .slp right after
// the game.
bool g_compress_replays = false;
void compress_earlier_replays(const std::string& replay_dir) {
  if (!g_compress_replays) return;
  if (replay_dir.empty()) return;
  const auto started = std::filesystem::file_time_type::clock::now();
  std::thread([replay_dir, started] {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
#elif defined(__linux__)
    // Linux niceness is per thread. Keep compression behind the game and renderer, and its disk reads
    // and writes behind everyone else's: the idle I/O class, for this thread only (ioprio_set with
    // IOPRIO_WHO_PROCESS and 0 names the calling thread; glibc has no wrapper).
    if (getpriority(PRIO_PROCESS, 0) < 19) setpriority(PRIO_PROCESS, 0, 19);
    syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, 0, 3 << 13 /* IOPRIO_CLASS_IDLE */);
#endif
    namespace fs = std::filesystem;
    std::vector<fs::path> found;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(fs::u8path(replay_dir), fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
      if (it.depth() > 3) { it.disable_recursion_pending(); continue; }
      std::error_code fe;
      if (!it->is_regular_file(fe) || fe || it->path().extension() != ".slp") continue;
      if (it->last_write_time(fe) >= started - std::chrono::minutes(1)) continue;   // not one still being written
      found.push_back(it->path());
    }
    size_t done = 0;
    uintmax_t before = 0, after = 0;
    for (const auto& p : found) {
      std::error_code fe;
      const uintmax_t size = fs::file_size(p, fe);
      const std::string out = slpz::compress_file(p.u8string());
      if (out.empty()) continue;
      ++done; before += size; after += fs::file_size(fs::u8path(out), fe);
    }
    if (done) host::log("replays: %zu earlier replays compressed to .slpz (%.1f MB to %.1f MB)", done, before / 1048576.0, after / 1048576.0);
  }).detach();
}

// A replay is written as Game_*.slp.part and named when whole (write_replay_recording,
// source_host_replays.cpp). A save that never wrote its bytes (a crashed match's that hung past the
// crash report's limit, a process ended between creating the file and writing it) leaves an empty one,
// which nothing lists or opens. At start the empty ones go, in the folders the writer saves into or
// falls back to (the saved folder, the launch folder, the data Replays folder) and their month folders
// (YYYY-MM), on a thread of its own so a slow folder never holds the start up. Only those folders: no
// other folder in them, and no link (a symlink, a junction, another reparse point) is followed or
// taken for a replay. Only one last written over 10 minutes ago goes: a save under way in another
// client (empty from its creation to its write, which on a folder shared over the network lasts until
// its close) or a download into the folder (Firefox's name.part) is never that old and still empty, so
// the look at its size and the removal can no longer take a file that just got its bytes. A hung save's
// leftover younger than that goes at a later start.
// One with bytes in it is a whole replay that could not be named, and is kept, unless the same replay
// was saved in full: the writer keeps such a .part until a finished copy is confirmed and removes it
// then; one it could not remove (read-only) stays beside the copy. Only the .part goes, when a finished
// Game_<time>[_N].slp (or its .slpz) in those folders, a plain file and not the .part itself under
// another name (a hard link), holds the same bytes. Each finished file is read at most once for its
// size and a hash; bytes are compared in full only where both match. A finished replay is never
// removed here.
void remove_unfinished_replay_parts(const std::vector<std::string>& replay_dirs) {
  if (replay_dirs.empty()) return;
  std::thread([replay_dirs] {
    namespace fs = std::filesystem;
    const auto old_before = fs::file_time_type::clock::now() - std::chrono::minutes(10);
    // A plain file or folder: not a link of any kind.
    const auto plain = [](const fs::path& path, bool folder) {
#ifdef _WIN32
      const DWORD attributes = GetFileAttributesW(path.c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
      return folder == ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
#else
      std::error_code ec;
      const auto status = fs::symlink_status(path, ec);
      return !ec && (folder ? fs::is_directory(status) : fs::is_regular_file(status));
#endif
    };
    const auto month = [](const std::string& name) {   // "2026-11", as ReplayDestination names it
      return name.size() == 7 && name.find('-') == 4 && name.rfind('-') == 4 &&
             name.find_first_not_of("0123456789-") == std::string::npos;
    };
    // The writer's folders: each one given, and the month folders in it.
    std::vector<fs::path> folders;
    const auto add = [&](const fs::path& folder) {
      const fs::path normal = folder.lexically_normal();
      if (std::find(folders.begin(), folders.end(), normal) == folders.end()) folders.push_back(normal);
    };
    for (const std::string& dir : replay_dirs) {
      if (dir.empty()) continue;
      const fs::path root = fs::u8path(dir);
      add(root);
      std::error_code ec;
      for (fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
           it.increment(ec))
        if (month(it->path().filename().u8string()) && plain(it->path(), true)) add(it->path());
    }
    const auto each_file = [&](const auto& visit) {
      for (const auto& folder : folders) {   // (auto: MSVC loses the fs alias in a generic lambda here)
        std::error_code ec;
        for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
             it.increment(ec))
          if (plain(it->path(), false)) visit(*it);
      }
    };
    const auto ends_with = [](const std::string& name, const char* tail) {
      const size_t size = std::strlen(tail);
      return name.size() > size && name.compare(name.size() - size, size, tail) == 0;
    };
    // The recording's time, "Game_20261130T101500", from its name without the extension; a second
    // recording of that second has "_<n>" after it.
    const auto stamp = [](std::string stem) {
      const size_t under = stem.rfind('_');
      if (under != std::string::npos && under > 4 && under + 1 < stem.size() &&
          stem.find_first_not_of("0123456789", under + 1) == std::string::npos)
        stem.erase(under);
      return stem;
    };
    const auto read_all = [](const fs::path& path, std::vector<uint8_t>& bytes) {
      std::ifstream in(path, std::ios::binary);
      if (!in) return false;
      bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
      return !in.bad();
    };
    const auto hash = [](const std::vector<uint8_t>& bytes) {   // FNV-1a
      uint64_t h = 14695981039346656037ull;
      for (const uint8_t b : bytes) h = (h ^ b) * 1099511628211ull;
      return h;
    };
    size_t removed = 0;
    std::vector<std::pair<fs::path, uintmax_t>> whole;   // old ones with bytes in them
    each_file([&](const fs::directory_entry& entry) {
      const std::string name = entry.path().filename().u8string();
      if (name.rfind("Game_", 0) != 0 || !ends_with(name, ".slp.part")) return;
      std::error_code fe;
      const uintmax_t size = entry.file_size(fe);
      if (fe) return;
      const auto written = fs::last_write_time(entry.path(), fe);
      if (fe || written > old_before) return;
      if (size) whole.emplace_back(entry.path(), size);
      else if (fs::remove(entry.path(), fe) && !fe) ++removed;
    });
    if (removed)
      host::log("replays: %zu empty unfinished replays (Game_*.slp.part, over 10 minutes old) left by an earlier session removed",
                removed);
    if (whole.empty()) return;
    std::set<std::string> wanted;
    for (const auto& [part, size] : whole) {
      const std::string name = part.filename().u8string();
      wanted.insert(stamp(name.substr(0, name.size() - 9)));
    }
    // The finished copies, by the recording's time. A .slp's size is known from its folder, a .slpz's
    // once it is read.
    struct Copy {
      fs::path path;
      uintmax_t size = 0;
      bool slpz = false, read = false, ok = false;
      uint64_t hash = 0;
    };
    std::map<std::string, std::vector<Copy>> finished;
    each_file([&](const fs::directory_entry& entry) {
      const std::string name = entry.path().filename().u8string();
      const size_t extension = ends_with(name, ".slpz") ? 5 : ends_with(name, ".slp") ? 4 : 0;
      if (!extension || name.rfind("Game_", 0) != 0) return;
      const std::string time = stamp(name.substr(0, name.size() - extension));
      if (!wanted.count(time)) return;
      Copy copy;
      copy.path = entry.path();
      copy.slpz = extension == 5;
      std::error_code fe;
      copy.size = copy.slpz ? 0 : entry.file_size(fe);
      if (!fe) finished[time].push_back(std::move(copy));
    });
    const auto read_copy = [&](const Copy& copy, std::vector<uint8_t>& bytes) {
      return copy.slpz ? slpz::read_replay(copy.path.u8string(), bytes) : read_all(copy.path, bytes);
    };
    for (const auto& [part, size] : whole) {
      const std::string name = part.filename().u8string();
      const auto copies = finished.find(stamp(name.substr(0, name.size() - 9)));
      if (copies == finished.end()) continue;
      std::vector<uint8_t> bytes;
      bool part_read = false, part_ok = false;
      uint64_t part_hash = 0;
      for (Copy& copy : copies->second) {
        if (!copy.slpz && copy.size != size) continue;   // another size: another replay, never read
        if (!copy.read) {   // once for every part: its size and hash
          std::vector<uint8_t> other;
          copy.read = true;
          copy.ok = read_copy(copy, other);
          copy.size = other.size();
          copy.hash = hash(other);
        }
        if (!copy.ok || copy.size != size) continue;
        if (!part_read) {
          part_read = true;
          part_ok = read_all(part, bytes) && bytes.size() == size;
          part_hash = part_ok ? hash(bytes) : 0;
        }
        if (!part_ok) break;
        if (copy.hash != part_hash) continue;
        // The same size and hash: the bytes compared in full, from a plain file that is not the .part.
        std::vector<uint8_t> other;
        std::error_code fe;
        if (!plain(copy.path, false) || fs::equivalent(part, copy.path, fe) || fe || !read_copy(copy, other) ||
            other != bytes)
          continue;
        if (fs::remove(part, fe) && !fe)
          host::log("replays: removed %s, an unfinished copy of the replay saved as %s", part.u8string().c_str(),
                    copy.path.u8string().c_str());
        break;
      }
    }
  }).detach();
}
