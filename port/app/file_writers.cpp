// Whether another program still writes a file (file_writers.h).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "file_writers.h"

#include <algorithm>
#include <cstdint>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#endif

namespace file_writers {

#ifdef _WIN32

// Opening it for writing while only allowing others to read fails with a sharing violation exactly
// when another handle can write it. Nothing is written; the handle is closed at once.
Writer probe(const std::filesystem::path& path) {
  HANDLE h = CreateFileW(path.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return Writer::Absent; }
  return GetLastError() == ERROR_SHARING_VIOLATION ? Writer::Present : Writer::Unknown;
}

// A handle that lets others only read: it cannot be had while another handle can write (sharing
// violation), and while it is open no one can open the file for writing. The file is deleted
// through it, so the name that is removed is the file that was read.
struct Hold::State {
  HANDLE h = INVALID_HANDLE_VALUE;
  FILETIME written{};
  ULARGE_INTEGER size{};
};

static bool handle_info(HANDLE h, FILETIME& written, ULARGE_INTEGER& size, DWORD* attributes = nullptr) {
  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(h, &info)) return false;
  written = info.ftLastWriteTime;
  size.HighPart = info.nFileSizeHigh;
  size.LowPart = info.nFileSizeLow;
  if (attributes) *attributes = info.dwFileAttributes;
  return true;
}

Hold::Hold(const std::filesystem::path& path, double) : state_(new State) {
  HANDLE h = CreateFileW(path.wstring().c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  DWORD attributes = 0;
  if (!handle_info(h, state_->written, state_->size, &attributes) ||
      (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
    CloseHandle(h);
    return;
  }
  state_->h = h;
}

Hold::~Hold() {
  if (state_->h != INVALID_HANDLE_VALUE) CloseHandle(state_->h);
}

bool Hold::ok() const { return state_->h != INVALID_HANDLE_VALUE; }

bool Hold::read(std::vector<uint8_t>& out) {
  if (!ok() || state_->size.QuadPart > (ULONGLONG)SIZE_MAX / 2) return false;
  out.resize((size_t)state_->size.QuadPart);
  LARGE_INTEGER start{};
  if (!SetFilePointerEx(state_->h, start, nullptr, FILE_BEGIN)) return false;
  size_t done = 0;
  while (done < out.size()) {
    const DWORD want = (DWORD)std::min<size_t>(out.size() - done, 1u << 30);
    DWORD got = 0;
    if (!ReadFile(state_->h, out.data() + done, want, &got, nullptr) || got == 0) return false;
    done += got;
  }
  return true;
}

bool Hold::unchanged() const {
  if (!ok()) return false;
  FILETIME written{};
  ULARGE_INTEGER size{};
  return handle_info(state_->h, written, size) && size.QuadPart == state_->size.QuadPart &&
         CompareFileTime(&written, &state_->written) == 0;
}

bool Hold::remove() {
  if (!unchanged()) return false;
  FILE_DISPOSITION_INFO gone{};
  gone.DeleteFile = TRUE;
  if (!SetFileInformationByHandle(state_->h, FileDispositionInfo, &gone, sizeof gone)) return false;
  CloseHandle(state_->h);   // the file goes when the last handle to it closes; this one is ours
  state_->h = INVALID_HANDLE_VALUE;
  return true;
}

#else  // Linux and the Mac

namespace {

double seconds_since(const struct timespec& t) {
  struct timespec now{};
  clock_gettime(CLOCK_REALTIME, &now);
  return (double)(now.tv_sec - t.tv_sec) + (double)(now.tv_nsec - t.tv_nsec) / 1e9;
}

#ifdef __linux__
const struct timespec& modified(const struct stat& st) { return st.st_mtim; }
#else
const struct timespec& modified(const struct stat& st) { return st.st_mtimespec; }
#endif

bool same_time(const struct timespec& a, const struct timespec& b) { return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec; }

#ifdef __linux__
// A read lease is refused (EAGAIN) while any descriptor anywhere can write the file, and once held,
// anyone opening the file for writing (or truncating it) waits until it is let go. Its break notice
// comes as SIGURG, ignored by default, instead of SIGIO, which would end the program.
bool take_lease(int fd) {
  return fcntl(fd, F_SETSIG, SIGURG) == 0 && fcntl(fd, F_SETLEASE, F_RDLCK) == 0;
}

// rename(2) that never replaces what is at `to` (renameat2's RENAME_NOREPLACE, called directly: older
// C libraries do not wrap it).
bool rename_no_replace(const char* from, const char* to) {
  return syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, 1u /* RENAME_NOREPLACE */) == 0;
}
#endif

}  // namespace

#ifdef __linux__
bool writer_visible(std::uint64_t device, std::uint64_t inode) {
  DIR* proc = opendir("/proc");
  if (!proc) return false;
  bool found = false;
  while (!found) {
    const dirent* process = readdir(proc);
    if (!process) break;
    const char* pid = process->d_name;
    if (*pid < '1' || *pid > '9') continue;
    const std::string base = std::string("/proc/") + pid;
    DIR* fds = opendir((base + "/fd").c_str());
    if (!fds) continue;   // another user's process, or gone
    while (!found) {
      const dirent* fd = readdir(fds);
      if (!fd) break;
      if (fd->d_name[0] == '.') continue;
      struct stat st{};
      if (fstatat(dirfd(fds), fd->d_name, &st, 0) != 0 || (std::uint64_t)st.st_dev != device ||
          (std::uint64_t)st.st_ino != inode)
        continue;
      // The descriptor's open flags, in octal, on the "flags:" line of its fdinfo.
      const int info = open((base + "/fdinfo/" + fd->d_name).c_str(), O_RDONLY | O_CLOEXEC);
      if (info < 0) continue;
      char text[512];
      const ssize_t n = ::read(info, text, sizeof text - 1);
      close(info);
      if (n <= 0) continue;
      text[n] = 0;
      const char* flags = std::strstr(text, "flags:");
      if (!flags) continue;
      const unsigned long mode = std::strtoul(flags + 6, nullptr, 8) & O_ACCMODE;
      found = mode == O_WRONLY || mode == O_RDWR;
    }
    closedir(fds);
  }
  closedir(proc);
  return found;
}
#endif

Writer probe(const std::filesystem::path& path) {
#ifdef __linux__
  // If a write races with the probe, closing the descriptor lets the lease go at once.
  const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) return Writer::Unknown;
  struct stat st{};
  const bool known = fstat(fd, &st) == 0;
  const bool leased = take_lease(fd);
  close(fd);
  if (leased) return Writer::Absent;
  // Refused (a writer somewhere, perhaps another user's, which /proc does not show) or no leases
  // here (the filesystem, or a file this user does not own).
  return known && writer_visible(st.st_dev, st.st_ino) ? Writer::Present : Writer::Unknown;
#else
  (void)path;
  return Writer::Unknown;
#endif
}

struct Hold::State {
  std::filesystem::path path;
  int fd = -1;
  bool leased = false;
  bool ok = false;
  struct stat at{};
};

Hold::Hold(const std::filesystem::path& path, double quiet_seconds) : state_(new State) {
  State& s = *state_;
  s.path = path;
  const int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) return;
  if (fstat(fd, &s.at) != 0 || !S_ISREG(s.at.st_mode)) { close(fd); return; }
  s.fd = fd;
#ifdef __linux__
  s.leased = take_lease(fd);
  if (s.leased) { s.ok = true; return; }
  if (errno == EAGAIN) return;   // open for writing somewhere
  if (writer_visible(s.at.st_dev, s.at.st_ino)) return;
#endif
  // No lease here: a file nothing visible writes, unchanged for a while.
  s.ok = seconds_since(modified(s.at)) >= quiet_seconds;
}

Hold::~Hold() {
  if (state_->fd >= 0) close(state_->fd);   // lets the lease go
}

bool Hold::ok() const { return state_->ok; }

#ifdef __linux__
int Hold::fd() const { return state_->ok ? state_->fd : -1; }
#endif

bool Hold::read(std::vector<uint8_t>& out) {
  const State& s = *state_;
  if (!s.ok || s.at.st_size < 0) return false;
  out.resize((size_t)s.at.st_size);
  size_t done = 0;
  while (done < out.size()) {
    const ssize_t got = pread(s.fd, out.data() + done, out.size() - done, (off_t)done);
    if (got < 0 && errno == EINTR) continue;
    if (got <= 0) return false;
    done += (size_t)got;
  }
  return true;
}

bool Hold::unchanged() const {
  const State& s = *state_;
  if (!s.ok) return false;
  struct stat now{}, named{};
  if (fstat(s.fd, &now) != 0 || lstat(s.path.c_str(), &named) != 0) return false;
  if (named.st_dev != s.at.st_dev || named.st_ino != s.at.st_ino) return false;   // another file there now
  if (now.st_size != s.at.st_size || !same_time(modified(now), modified(s.at))) return false;
#ifdef __linux__
  // A lease being broken reads as none: someone is waiting to write it.
  if (s.leased) return fcntl(s.fd, F_GETLEASE) == F_RDLCK;
  return !writer_visible(s.at.st_dev, s.at.st_ino);
#else
  return true;
#endif
}

bool Hold::remove() {
  State& s = *state_;
  if (!unchanged()) return false;
#ifdef __linux__
  if (s.leased) {
    // Out of its name first, so nothing can open it by that name any more, then checked again: a writer
    // that found it just before could have its write access by now (a fresh lease is refused) or be
    // waiting on ours (the lease reads as broken). Then it is put back instead of removed.
    const std::filesystem::path aside = s.path.parent_path() /
        ("." + s.path.filename().string() + "." + std::to_string(getpid()) + ".removing");
    if (!rename_no_replace(s.path.c_str(), aside.c_str())) return false;
    bool still = fcntl(s.fd, F_GETLEASE) == F_RDLCK;
    if (still) {
      const int again = open(aside.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
      struct stat st{};
      still = again >= 0 && fstat(again, &st) == 0 && st.st_dev == s.at.st_dev && st.st_ino == s.at.st_ino &&
              take_lease(again);
      if (again >= 0) close(again);
    }
    if (still && unlink(aside.c_str()) == 0) { s.ok = false; return true; }
    rename_no_replace(aside.c_str(), s.path.c_str());
    return false;
  }
#endif
  if (unlink(s.path.c_str()) != 0) return false;
  s.ok = false;
  return true;
}

#endif

}  // namespace file_writers
