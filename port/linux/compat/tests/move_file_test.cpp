// MoveFileExA without MOVEFILE_REPLACE_EXISTING (port/linux/compat/compat.cpp) never replaces a file,
// in one step: a name another process takes at the same moment is never written over, and a link that
// points nowhere counts as taken (a look first, then rename(), saw neither). The replay save names a
// finished recording this way (source_host_replays.cpp).
// SPDX-License-Identifier: GPL-2.0-or-later
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}
void put(const std::string& path, const char* text) {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) { std::perror(path.c_str()); std::exit(1); }
  std::fputs(text, f);
  std::fclose(f);
}
std::string get(const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return "<none>";
  char b[64] = {};
  const size_t n = std::fread(b, 1, sizeof b - 1, f);
  std::fclose(f);
  return std::string(b, n);
}
bool exists(const std::string& path) {
  struct stat st {};
  return lstat(path.c_str(), &st) == 0;
}
}  // namespace

int main() {
  const char* tmp = std::getenv("TMPDIR");
  std::string dir = std::string(tmp && *tmp ? tmp : "/tmp") + "/mu_move_file_XXXXXX";
  if (!mkdtemp(dir.data())) { std::perror("mkdtemp"); return 1; }
  const std::string from = dir + "/a.part", to = dir + "/a.slp", other = dir + "/b.slp";

  // A free name: moved.
  put(from, "whole");
  check(MoveFileExA(from.c_str(), to.c_str(), 0) != 0, "a free name is taken");
  check(!exists(from) && get(to) == "whole", "the file is at its new name only");

  // A file at the name: refused with ERROR_ALREADY_EXISTS, both left as they were.
  put(from, "new");
  check(MoveFileExA(from.c_str(), to.c_str(), 0) == 0 && GetLastError() == ERROR_ALREADY_EXISTS,
        "a name with a file is refused (ERROR_ALREADY_EXISTS)");
  check(get(to) == "whole" && get(from) == "new", "a refused rename changes neither file");

  // A link at the name that points nowhere: taken too (the look before rename() did not see it, and
  // rename() replaced the link).
  const std::string dangling = dir + "/c.slp";
  check(symlink((dir + "/nothing").c_str(), dangling.c_str()) == 0, "symlink");
  check(MoveFileExA(from.c_str(), dangling.c_str(), 0) == 0 && GetLastError() == ERROR_ALREADY_EXISTS,
        "a name held by a link that points nowhere is refused");
  struct stat st {};
  check(lstat(dangling.c_str(), &st) == 0 && S_ISLNK(st.st_mode) && exists(from), "the link and the file are left alone");

  // MOVEFILE_REPLACE_EXISTING still replaces.
  check(MoveFileExA(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0 && get(to) == "new" && !exists(from),
        "MOVEFILE_REPLACE_EXISTING replaces the file");

  // Another writer that creates the name exclusively at the same moment: never both, so its file is
  // never replaced.
  int both = 0;
  for (int round = 0; round < 400; ++round) {
    put(from, "renamed");
    unlink(other.c_str());
    std::atomic<int> ready{0};
    bool created = false;
    std::thread writer([&] {
      ready.fetch_add(1);
      while (ready.load() < 2) {}
      const int fd = open(other.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
      if (fd >= 0) {
        created = true;
        if (write(fd, "created", 7) != 7) {}
        close(fd);
      }
    });
    ready.fetch_add(1);
    while (ready.load() < 2) {}
    const bool moved = MoveFileExA(from.c_str(), other.c_str(), 0) != 0;
    writer.join();
    if (moved && created) ++both;
    if (!moved) unlink(from.c_str());
  }
  check(both == 0, "a name created at the same moment is never written over");

  for (const std::string& p : {from, to, other, dangling}) unlink(p.c_str());
  rmdir(dir.c_str());
  if (g_failures) return 1;
  std::printf("move_file: ok\n");
  return 0;
}
