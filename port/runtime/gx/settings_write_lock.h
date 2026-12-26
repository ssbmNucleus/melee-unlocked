// Cross-process lock kept separate from the file so writers can replace it atomically.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>
#include <chrono>
#include <filesystem>
#include <thread>
#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace gx {
class SettingsWriteLock {
public:
  SettingsWriteLock(std::filesystem::path path, bool wait) {
    path += ".lock";
#ifdef _WIN32
    for (int attempt = 0; ; ++attempt) {
      file_ = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                          FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
      if (file_ != INVALID_HANDLE_VALUE) break;
      const DWORD error = GetLastError();
      if (!wait || attempt >= 35 ||
          (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED)) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
#else
    const int fd = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0666);
    if (fd < 0) { SetLastError(errno); return; }
    for (int attempt = 0; ; ++attempt) {
      if (flock(fd, LOCK_EX | LOCK_NB) == 0) { file_ = fd; return; }
      const int error = errno;
      if (!wait || attempt >= 35 || (error != EWOULDBLOCK && error != EINTR)) {
        close(fd);
        SetLastError(error);
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
#endif
  }
  ~SettingsWriteLock() {
    if (!*this) return;
    const DWORD error = GetLastError();
#ifdef _WIN32
    CloseHandle(file_);
#else
    close(file_);  // Keep the lock file so every writer locks the same inode.
#endif
    SetLastError(error);
  }
  explicit operator bool() const {
#ifdef _WIN32
    return file_ != INVALID_HANDLE_VALUE;
#else
    return file_ >= 0;
#endif
  }
  SettingsWriteLock(const SettingsWriteLock&) = delete;
  SettingsWriteLock& operator=(const SettingsWriteLock&) = delete;
private:
#ifdef _WIN32
  HANDLE file_ = INVALID_HANDLE_VALUE;
#else
  int file_ = -1;
#endif
};

}  // namespace gx
