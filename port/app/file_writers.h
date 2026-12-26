// Whether another program still writes a file. Replay playback asks it of a recording with no Game End
// yet, --compress-replays asks it before an .slp goes, and the Linux launcher asks it before it copies an
// old install's data to another drive. Windows answers by handle sharing. Linux answers with a read lease
// (refused while the file is open for writing anywhere) and, where the lease is refused or unavailable,
// by looking for a writable descriptor of the file in /proc (only this user's processes can be seen).
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace file_writers {

// Absent: nothing has the file open for writing. Present: something does. Unknown: it cannot be told
// (a filesystem or owner without leases, or a refused lease with no writer in sight).
enum class Writer { Absent, Present, Unknown };
Writer probe(const std::filesystem::path& path);

// A file held so that nothing new can start writing it while it is read (Windows: a handle that shares
// only reading; Linux: a read lease), read through that hold, and removed only if it is still the same
// file, with the same size and write time, and nothing writes it. A symbolic link is never held.
class Hold {
 public:
  // quiet_seconds: where no lease can be had, the file must also have been unchanged this long.
  Hold(const std::filesystem::path& path, double quiet_seconds);
  ~Hold();
  Hold(const Hold&) = delete;
  Hold& operator=(const Hold&) = delete;

  bool ok() const;                        // held, and nothing writes it
  bool read(std::vector<uint8_t>& out);   // the whole file, read through the hold
  bool unchanged() const;                 // the same file at the path, size and time, and still no writer
  bool remove();                          // unchanged(), then the file is gone
#ifdef __linux__
  int fd() const;                         // the held descriptor (read only), -1 when not held
#endif

 private:
  struct State;
  std::unique_ptr<State> state_;
};

#ifdef __linux__
// A descriptor open for writing on the file with this device and inode, in a process this user can see.
bool writer_visible(std::uint64_t device, std::uint64_t inode);
#endif

}  // namespace file_writers
