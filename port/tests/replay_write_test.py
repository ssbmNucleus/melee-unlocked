"""Fault-injected replay publication with synthetic bytes and no native game."""
import argparse
from pathlib import Path

from online_menu_test import fixture
from priority_regressions_test import Regressions


# Use the Linux DWORD type even on the Windows test laptop. Compile the Linux
# publication branch with the same variadic format checks that caught the fixes.
STUBS = r'''
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>
#undef _WIN32
namespace fs = std::filesystem;
using DWORD = unsigned int;
using HANDLE = int;
constexpr HANDLE INVALID_HANDLE_VALUE = -1;
enum : DWORD {
  GENERIC_WRITE = 1, FILE_SHARE_READ, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
  ERROR_FILE_EXISTS, ERROR_ALREADY_EXISTS, ERROR_SHARING_VIOLATION, ERROR_ACCESS_DENIED,
  OPEN_ERROR = 112, RENAME_ERROR = 17, FLUSH_ERROR = 29, CLOSE_ERROR = 37, DELETE = 1 << 14
};
enum class Fault { None, Open, ShortWrite, Flush, Rename, Close, Collision, BusyRename };
struct FixtureClock {
  static int ticks;
  static std::chrono::steady_clock::time_point now() {
    return std::chrono::steady_clock::time_point{} + std::chrono::seconds(ticks++);
  }
};
int FixtureClock::ticks;
constexpr bool windows_rename =
#ifdef FIXTURE_WINDOWS_RENAME
    true;
#else
    false;
#endif
struct FILE_RENAME_INFO {
  bool ReplaceIfExists;
  void* RootDirectory;
  DWORD FileNameLength;
  wchar_t FileName[1];
};
constexpr int FileRenameInfo = 1, FALSE = 0;
Fault fault;
DWORD system_error;
std::map<fs::path, std::vector<uint8_t>> stored;
fs::path opened;
std::vector<std::string> journal;
std::string log_line;

DWORD GetLastError() { return system_error; }

HANDLE CreateFileW(const fs::path::value_type* path, DWORD access, DWORD share,
                   void*, DWORD disposition, DWORD attributes, void*) {
  assert(access == (GENERIC_WRITE | (windows_rename ? DELETE : 0)));
  assert(share == FILE_SHARE_READ && disposition == CREATE_NEW);
  assert(attributes == FILE_ATTRIBUTE_NORMAL);
  opened = fs::path(path);
  if (fault == Fault::Open) { system_error = OPEN_ERROR; return INVALID_HANDLE_VALUE; }
  if (stored.count(opened)) { system_error = ERROR_FILE_EXISTS; return INVALID_HANDLE_VALUE; }
  stored[opened] = {};
  journal.emplace_back("open");
  return 1;
}
bool WriteFile(HANDLE handle, const void* source, DWORD size, DWORD* written, void*) {
  assert(handle == 1);
  journal.emplace_back("write");
  *written = fault == Fault::ShortWrite ? size - 1 : size;
  const auto* bytes = static_cast<const uint8_t*>(source);
  stored.at(opened).assign(bytes, bytes + *written);
  return true;
}
bool FlushFileBuffers(HANDLE handle) {
  assert(handle == 1);
  journal.emplace_back("flush");
  if (fault != Fault::Flush) return true;
  system_error = FLUSH_ERROR;
  return false;
}
bool MoveFileExW(const fs::path::value_type* from, const fs::path::value_type* to, DWORD flags) {
  assert(flags == 0 && fs::path(from) == opened);
  journal.emplace_back("rename");
  if (fault == Fault::Rename) { system_error = RENAME_ERROR; return false; }
  if (fault == Fault::BusyRename && std::count(journal.begin(), journal.end(), "rename") == 1) {
    system_error = ERROR_SHARING_VIOLATION;
    return false;
  }
  if (fault == Fault::Collision && fs::path(to).filename() == "Game_fixture.slp") {
    stored[fs::path(to)] = {9, 8, 7};
    system_error = ERROR_ALREADY_EXISTS;
    return false;
  }
  assert(!stored.count(fs::path(to)));
  stored[fs::path(to)] = std::move(stored.at(fs::path(from)));
  stored.erase(fs::path(from));
  return true;
}
bool SetFileInformationByHandle(HANDLE handle, int mode, FILE_RENAME_INFO* info, DWORD available) {
  assert(handle == 1 && mode == FileRenameInfo && !info->ReplaceIfExists && info->RootDirectory == nullptr);
  assert(info->FileNameLength % sizeof(wchar_t) == 0);
  assert(available >= offsetof(FILE_RENAME_INFO, FileName) + info->FileNameLength);
  const fs::path to(std::wstring(info->FileName, info->FileNameLength / sizeof(wchar_t)));
  return MoveFileExW(opened.c_str(), to.c_str(), 0);
}
bool CloseHandle(HANDLE handle) {
  assert(handle == 1);
  journal.emplace_back("close");
  if (fault != Fault::Close) return true;
  system_error = CLOSE_ERROR;
  return false;
}
bool DeleteFileW(const fs::path::value_type* path) {
  journal.emplace_back("erase");
  return stored.erase(fs::path(path)) != 0;
}
namespace host {
namespace test_env { const char* getenv(const char*) { return nullptr; } }
__attribute__((format(gnu_printf, 1, 2)))
void log(const char* format, ...) {
  char line[768];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof line, format, args);
  va_end(args);
  log_line = line;
}
}
std::atomic<int64_t> g_closing_since_ms;
char g_closing_path[512];
int64_t steady_ms() { return 84; }
struct ReplayWrite { bool saved; fs::path out, kept; };
'''

CHECKS = r'''
int main() {
  const auto folder = fs::temp_directory_path() / (windows_rename ? "replay-win-fixture" : "replay-posix-fixture");
  const auto target = folder / "Game_fixture.slp";
  const auto part = folder / "Game_fixture.slp.part";
  const std::vector<uint8_t> replay{0x7B, 0x55, 0x42, 0x4A};
  for (Fault selected : {Fault::None, Fault::Open, Fault::ShortWrite, Fault::Flush,
                         Fault::Rename, Fault::Close, Fault::Collision, Fault::BusyRename}) {
    if (windows_rename && selected == Fault::Flush) continue;
    FixtureClock::ticks = 0;
    const std::vector<std::string> prefix = windows_rename ? std::vector<std::string>{"open", "write"} :
                                                           std::vector<std::string>{"open", "write", "flush"};
    fault = selected;
    stored.clear();
    journal.clear();
    log_line.clear();
    const auto save = write_replay_file(folder, "Game_fixture.slp", replay, true);
    assert(g_closing_since_ms == 0);
    assert(save.saved == (fault == Fault::None || fault == Fault::Close || fault == Fault::Collision || fault == Fault::BusyRename));
    if (fault == Fault::Open) {
      assert(journal.empty() && stored.empty());
      assert(log_line.find("error 112") != std::string::npos);
    } else if (fault == Fault::ShortWrite) {
      assert((journal == std::vector<std::string>{"open", "write", "close", "erase"}));
      assert(!save.saved && save.kept.empty() && stored.empty());
    } else if (fault == Fault::Flush) {
      assert((journal == std::vector<std::string>{"open", "write", "flush", "close"}));
      assert(stored.size() == 1 && stored.at(part) == replay && save.kept == part);
      assert(log_line.find("could not be flushed to disk (error 29)") != std::string::npos);
    } else if (fault == Fault::Rename) {
      auto expected = prefix;
      expected.insert(expected.end(), {"rename", "close"});
      assert(journal == expected);
      assert(stored.size() == 1 && stored.at(part) == replay && save.kept == part);
      assert(log_line.find("could not be named") != std::string::npos);
      assert(log_line.find("error 17") != std::string::npos);
    } else if (fault == Fault::Collision) {
      const auto second = folder / "Game_fixture_1.slp";
      auto expected = prefix;
      expected.insert(expected.end(), {"rename", "rename", "close"});
      assert(journal == expected);
      assert((stored.at(target) == std::vector<uint8_t>{9, 8, 7}));
      assert(stored.at(second) == replay && !stored.count(part) && save.out == second);
    } else {
      auto expected = prefix;
      expected.push_back("rename");
      if (fault == Fault::BusyRename) expected.push_back("rename");
      expected.push_back("close");
      assert(journal == expected);
      assert(stored.size() == 1 && stored.at(target) == replay && save.out == target);
      assert(save.kept.empty());
      if (fault == Fault::Close)
        assert(log_line.find("closing its file reported error 37") != std::string::npos);
      else
        assert(log_line.find("closing its file took 1.0 s") != std::string::npos);
    }
  }

  stored[part] = replay;
  std::ofstream(target, std::ios::binary) << "other bytes";
  remove_kept_parts({part}, target, replay);
  assert(stored.count(part));
  {
    std::ofstream out(target, std::ios::binary);
    out.write(reinterpret_cast<const char*>(replay.data()), replay.size());
  }
  remove_kept_parts({part}, target, replay);
  assert(!stored.count(part));
  fs::remove(target);
  fs::remove(folder);
}
'''


def run(override=None):
    case = Regressions(override)
    source = case.read("port/app/source_host_replays.cpp")
    if "static ReplayWrite write_replay_file(" in source:
        production = fixture.extract(source, "write_replay_file")
        production += fixture.extract(source, "remove_kept_parts")
        production = production.replace("std::chrono::steady_clock", "FixtureClock")
        production = production.replace("_WIN32", "FIXTURE_WINDOWS_RENAME")
        for name, flags in (("posix", ()), ("windows", ("-DFIXTURE_WINDOWS_RENAME",))):
            case.run("replay-write-" + name, STUBS + production + CHECKS, "-Werror=format", *flags)
        return
    else:
        # Compile the actual older writer's platform branch, before it became
        # write_replay_file. The parent proof expects a diagnostic, not a run.
        start = source.index("    std::error_code ec;", source.index("auto write = [file ="))
        end = source.index("\n  };", start)
        production = ('namespace net_trace { void replay_saved(const char*) {} }\n'
                      'void write_replay_file(const fs::path& dir, const std::string& name, '
                      'const std::vector<uint8_t>& file) {\n' + source[start:end] + '\n}')
        checks = "int main() {}"
    case.run("replay-write-faults", STUBS + production + checks, "-Werror=format")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--override", type=Path)
    run(parser.parse_args().override)
