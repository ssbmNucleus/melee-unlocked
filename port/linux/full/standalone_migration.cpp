// Nucleus.sh one-time data move: `melee_source --move-standalone-data <old> <data> <marker>`.
// Moves player data from an older extraction into $XDG_DATA_HOME/Nucleus Client while holding
// exclusive locks on both folders (same-FS RENAME_NOREPLACE / hard-link; cross-FS staged copy via
// file_writers.h). Tested by port/tests/linux_standalone_test.py.
// Exit: 0 done, 1 failed (stdout has user message), 2 files in use, 3 old-folder program running,
// 4 done with name collisions kept in old folder, 5 another copy using data folder.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifdef __linux__
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

#include "file_writers.h"

namespace standalone_migration {
namespace {

// What the earlier releases kept beside Nucleus.sh: the folders of its run line (User: the Slippi files,
// the memory card with sram.bin and sound-mode.txt beside it, the remembered disc; Replays) and what the
// game keeps beside its settings file: GeckoCodes.ini (settings_file.cpp), plugin-approvals.json
// (plugin_gate.cpp; only the Windows build reads it today), ControllerProfiles (controller_profiles.cpp),
// PhobGCC (phob_store.cpp), CosmeticMods (cosmetic_profile.cpp),
// OpponentSkins (skin_fetch.cpp), plus optional entries from startup.
// Left out on purpose:
//   - beside the settings file, nothing of the player's: port-settings.ini.lock and .tmp (a save's working
//     files), LagTestGeckoCodes.ini (written afresh for each lag test), plugins-run (one run's plugin
//     copies, removed as it ends), ModsMenuPictures (pictures from the site, fetched again when missing),
//     Portraits (only the desktop app puts them there, beside its own settings);
//   - in the extraction, what this release still reads and writes there, in the working folder Nucleus.sh
//     starts the game in or beside the program, so it is not left behind: melee_port.log,
//     melee_settings.log and the earlier sessions' logs, melee_port_crash.txt, shadercache,
//     MusicPacks, Borders, TexturePacks, Load,
//     fighters and TM. Generated Sys files were never in the extraction (sysgen keeps them out of it).
const char* const kEntries[] = {"port-settings.ini", "GeckoCodes.ini", "plugin-approvals.json", "User", "Replays",
                                "CosmeticMods", "OpponentSkins",
                                "ControllerProfiles", "PhobGCC"};
enum Exit { kDone = 0, kFailed = 1, kDeferred = 2, kFolderInUse = 3, kDoneWithKept = 4, kDataInUse = 5 };

bool within(const std::string& path, const std::string& folder) {
  return path == folder || (path.size() > folder.size() && path.compare(0, folder.size(), folder) == 0 &&
                            path[folder.size()] == '/');
}

std::string real(const std::string& path) {
  char* resolved = realpath(path.c_str(), nullptr);
  if (!resolved) return {};
  std::string out(resolved);
  std::free(resolved);
  return out;
}

std::string parent_of(const std::string& path) {
  const size_t slash = path.rfind('/');
  return slash == 0 ? "/" : path.substr(0, slash);
}

std::string trimmed(std::string path) {
  while (path.size() > 1 && path.back() == '/') path.pop_back();
  return path;
}

// rename(2) that never replaces what is at `to`: 0, or the errno (EEXIST: the name is taken). Where the
// filesystem has no RENAME_NOREPLACE, a hard link and an unlink do the same (not for folders, which are
// never renamed here); ENOTSUP where it has neither.
int rename_no_replace(const std::string& from, const std::string& to) {
  if (syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), 1u /* RENAME_NOREPLACE */) == 0) return 0;
  if (errno != EINVAL && errno != ENOSYS && errno != EOPNOTSUPP) return errno;
  if (link(from.c_str(), to.c_str()) != 0) {
    const int error = errno;
    return error == EPERM || error == EOPNOTSUPP || error == ENOTSUP || error == ENOSYS || error == EMLINK ? ENOTSUP
                                                                                                         : error;
  }
  if (unlink(from.c_str()) == 0) return 0;
  const int error = errno;
  unlink(to.c_str());
  return error;
}

// A folder held alone: flock on a descriptor of it, which every game holds shared (main.cpp). `busy`: a
// game holds it; `error`: the folder could not be opened or locked.
struct FolderLock {
  int fd = -1, error = 0;
  bool busy = false;
  explicit FolderLock(const std::string& folder) {
    fd = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) { error = errno; return; }
    while (flock(fd, LOCK_EX | LOCK_NB) != 0) {
      if (errno == EINTR) continue;
      if (errno == EWOULDBLOCK) busy = true;
      else error = errno;
      return;
    }
  }
  ~FolderLock() { if (fd >= 0) close(fd); }
  FolderLock(const FolderLock&) = delete;
  FolderLock& operator=(const FolderLock&) = delete;
};

// Whether `path` holds anything to move: a file, a link, anything but folders with nothing in them (the
// package makes User/Slippi and Replays empty). What cannot be read counts, so the move says what failed.
bool holds_something(const std::string& path) {
  struct stat st{};
  if (lstat(path.c_str(), &st) != 0) return errno != ENOENT;
  if (!S_ISDIR(st.st_mode)) return true;
  DIR* dir = opendir(path.c_str());
  if (!dir) return errno != ENOENT;
  bool found = false;
  while (!found) {
    errno = 0;
    const dirent* e = readdir(dir);
    if (!e) { found = errno != 0; break; }
    if (std::strcmp(e->d_name, ".") != 0 && std::strcmp(e->d_name, "..") != 0) found = holds_something(path + "/" + e->d_name);
  }
  closedir(dir);
  return found;
}

void sync_folder(const std::string& folder) {
  const int fd = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd >= 0) { fsync(fd); close(fd); }
}

// A program started from inside `folder` (its executable there, even since removed or replaced),
// other than this one. Only this user's processes can be read.
bool program_running_from(const std::string& folder, std::string& which) {
  DIR* proc = opendir("/proc");
  if (!proc) return false;
  const std::string self = std::to_string(getpid());
  bool found = false;
  while (const dirent* e = readdir(proc)) {
    if (e->d_name[0] < '1' || e->d_name[0] > '9' || self == e->d_name) continue;
    char exe[PATH_MAX];
    const ssize_t n = readlink((std::string("/proc/") + e->d_name + "/exe").c_str(), exe, sizeof exe - 1);
    if (n <= 0) continue;
    std::string path(exe, (size_t)n);
    const std::string deleted = " (deleted)";
    if (path.size() > deleted.size() && path.compare(path.size() - deleted.size(), deleted.size(), deleted) == 0)
      path.resize(path.size() - deleted.size());
    if (within(path, folder)) { which = path + " (process " + e->d_name + ")"; found = true; break; }
  }
  closedir(proc);
  return found;
}

class Move {
 public:
  std::string old_dir, data_dir, staging;
  std::vector<const char*> entries;
  FILE* log = nullptr;
  unsigned moved = 0, kept = 0, deferred = 0, failed = 0, staged = 0;
  // The first failure, for the player's message: what, why, and whether it was reading the old entry.
  std::string failed_path;
  int failed_error = 0;
  bool failed_reading = false;

  __attribute__((format(printf, 2, 3))) void note(const char* format, ...) {
    char text[4096];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    std::fprintf(stderr, "data move: %s\n", text);
    if (log) {
      char when[32] = "";
      const std::time_t now = std::time(nullptr);
      std::tm local{};
      if (localtime_r(&now, &local)) std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &local);
      std::fprintf(log, "%s %s\n", when, text);
      std::fflush(log);
    }
  }

  void move(const std::string& from, const std::string& to) {
    struct stat st{};
    if (lstat(from.c_str(), &st) != 0) {
      if (errno != ENOENT) fail(from, errno, true);
      return;
    }
    if (S_ISLNK(st.st_mode)) return move_link(from, to);
    if (S_ISDIR(st.st_mode)) return move_folder(from, to, st);
    const int error = rename_no_replace(from, to);
    if (!error) { ++moved; return; }
    if (error == EEXIST) return keep(from, to);
    if (error != EXDEV && error != ENOTSUP) return fail(from, error);
    // Another drive, or a drive that cannot take a name without the risk of replacing one: the copy path.
    if (S_ISREG(st.st_mode)) return copy_across(from, to, st);
    ++kept;
    note("kept %s: not a file or folder, and it cannot be renamed into the data folder", from.c_str());
  }

  void fail(const std::string& what, int error, bool reading = false) {
    ++failed;
    if (failed_path.empty()) { failed_path = what; failed_error = error; failed_reading = reading; }
    note("could not move %s: %s", what.c_str(), std::strerror(error));
  }

  // One sentence for the player: what failed and what to do (Nucleus.sh adds that nothing was lost).
  std::string plain() const {
    const std::string more = failed > 1 ? " (and " + std::to_string(failed - 1) + " more, listed in migration.log)" : "";
    switch (failed_error) {
      case ENOSPC:
      case EDQUOT:
        return "The drive that holds " + data_dir + " is full" + more + ". Free some space on it, then start "
               "Nucleus Unlocked again.";
      case EROFS:
        return failed_path + " is on a drive that is read-only" + more + ". Make that drive writable, or set "
               "XDG_DATA_HOME to a folder on another drive, then start Nucleus Unlocked again.";
      case EACCES:
      case EPERM:
        return "Your account is not allowed to " + std::string(failed_reading ? "read " : "change ") + failed_path +
               more + ". Give your account access to it (for example: chmod -R u+rwX on that folder), then start "
               "Nucleus Unlocked again.";
      case EIO:
        return failed_path + " could not be read: the drive reported an error" + more + ". Copy what you can of it "
               "to a safe place and take it out of " + old_dir + ", then start Nucleus Unlocked again.";
      default:
        return failed_path + " could not be moved (" + std::strerror(failed_error) + ")" + more + ". Fix that, "
               "then start Nucleus Unlocked again.";
    }
  }

 private:
  void keep(const std::string& from, const std::string& to) {
    ++kept;
    note("kept %s: %s already exists", from.c_str(), to.c_str());
  }

  // Merged: what the data folder already has stays, the rest moves in, one entry at a time (a
  // relative link inside moves as a link, never inside a renamed folder at another depth).
  void move_folder(const std::string& from, const std::string& to, const struct stat& st) {
    struct stat there{};
    bool made = false;
    if (lstat(to.c_str(), &there) == 0) {
      if (!S_ISDIR(there.st_mode)) return keep(from, to);
    } else if (errno != ENOENT || mkdir(to.c_str(), 0700) != 0) {
      return fail(to, errno);
    } else {
      made = true;
    }
    DIR* dir = opendir(from.c_str());
    if (!dir) return fail(from, errno, true);
    std::vector<std::string> names;
    while (const dirent* e = readdir(dir))
      if (std::strcmp(e->d_name, ".") != 0 && std::strcmp(e->d_name, "..") != 0) names.emplace_back(e->d_name);
    closedir(dir);
    for (const auto& name : names) move(from + "/" + name, to + "/" + name);
    if (made) chmod(to.c_str(), st.st_mode & 07777);   // after filling it: the old mode may not allow writing
    rmdir(from.c_str());   // stays while anything in it stayed
  }

  void move_link(const std::string& from, const std::string& to) {
    struct stat there{};
    if (lstat(to.c_str(), &there) == 0) return keep(from, to);
    std::vector<char> buffer(PATH_MAX + 1);
    const ssize_t n = readlink(from.c_str(), buffer.data(), buffer.size() - 1);
    if (n <= 0) return fail(from, errno, true);
    const std::string text(buffer.data(), (size_t)n);
    const std::string written = text[0] == '/' ? text : parent_of(from) + "/" + text;
    std::string place = real(written);   // where it leads now, through every link
    if (place.empty()) place = std::filesystem::path(written).lexically_normal().string();   // leads nowhere
    place = trimmed(place);
    std::string target;
    if (within(place, old_dir)) {
      for (const char* entry : entries) {
        const std::string moving = old_dir + "/" + entry;
        if (within(place, moving)) { target = data_dir + "/" + entry + place.substr(moving.size()); break; }
      }
      if (target.empty()) {
        target = place;
        note("%s leads into the old folder (%s): that folder must be kept", from.c_str(), place.c_str());
      }
    } else {
      target = text[0] == '/' ? text : place;
    }
    if (symlink(target.c_str(), to.c_str()) != 0) {
      if (errno == EEXIST) return keep(from, to);
      return fail(to, errno);
    }
    if (unlink(from.c_str()) != 0) {
      const int error = errno;
      unlink(to.c_str());
      return fail(from, error);
    }
    ++moved;
    if (target != text) note("%s now leads to %s (was %s)", to.c_str(), target.c_str(), text.c_str());
  }

  // The copy path (another drive, or one without no-replace names): held (nothing writing it, nothing can
  // start), copied to the staging folder, published, then removed through the hold. A file in use or
  // changed waits.
  void copy_across(const std::string& from, const std::string& to, const struct stat& st) {
    struct stat there{};
    if (lstat(to.c_str(), &there) == 0) return keep(from, to);
    // A file that cannot be read is a failure to tell the player, not a file in use.
    const int readable = open(from.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (readable < 0) return fail(from, errno, true);
    close(readable);
    file_writers::Hold hold(from, 0.0);
    if (!hold.ok()) {
      ++deferred;
      note("not moved yet: %s is open for writing by another program (it moves on a later start)", from.c_str());
      return;
    }
    const std::string part = staging + "/" + std::to_string(++staged);
    const int out = open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (out < 0) return fail(to, errno);
    bool ok = true, reading = false;
    std::vector<char> buffer(1 << 20);
    for (off_t at = 0; ok;) {
      const ssize_t got = pread(hold.fd(), buffer.data(), buffer.size(), at);
      if (got < 0 && errno == EINTR) continue;
      if (got <= 0) { ok = got == 0; reading = !ok; break; }
      for (ssize_t done = 0; ok && done < got;) {
        const ssize_t put = write(out, buffer.data() + done, (size_t)(got - done));
        if (put < 0 && errno == EINTR) continue;
        ok = put > 0;
        if (ok) done += put;
      }
      at += got;
    }
    int error = ok ? 0 : errno;
    const struct timespec times[2] = {st.st_atim, st.st_mtim};
    if (ok && (fchmod(out, st.st_mode & 07777) != 0 || fsync(out) != 0)) { ok = false; error = errno; }
    futimens(out, times);
    if (close(out) != 0 && ok) { ok = false; error = errno; }
    if (!ok) {
      unlink(part.c_str());
      return fail(reading ? from : to, error ? error : EIO, reading);
    }
    if (!hold.unchanged()) {
      unlink(part.c_str());
      ++deferred;
      note("not moved yet: %s changed while it was copied (it moves on a later start)", from.c_str());
      return;
    }
    const int published_error = rename_no_replace(part, to);
    if (published_error) {
      unlink(part.c_str());
      if (published_error == EEXIST) return keep(from, to);
      return fail(to, published_error);
    }
    struct stat published{};
    lstat(to.c_str(), &published);
    sync_folder(parent_of(to));
    errno = 0;
    if (!hold.remove()) {
      // The copy goes, the original stays: something reached it after the copy was made, or it could not
      // be taken out of the old folder.
      const int removal = errno;
      const bool reached = !hold.unchanged();
      struct stat now{};
      if (lstat(to.c_str(), &now) == 0 && now.st_dev == published.st_dev && now.st_ino == published.st_ino)
        unlink(to.c_str());
      if (!reached && (removal == EACCES || removal == EPERM || removal == EROFS || removal == EIO))
        return fail(from, removal);
      ++deferred;
      if (reached)
        note("not moved yet: %s was opened for writing while it was moved (it moves on a later start)", from.c_str());
      else
        note("not moved yet: %s could not be taken out of the old folder (%s; it moves on a later start)",
             from.c_str(), std::strerror(removal));
      return;
    }
    ++moved;
  }
};

// 0, or the errno.
int write_marker(const char* marker, const std::string& old_dir, const std::string& data_dir) {
  const int done = open(marker, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (done < 0) return errno;
  const std::string what = old_dir + "\n";
  int error = 0;
  if (write(done, what.data(), what.size()) != (ssize_t)what.size() || fsync(done) != 0) error = errno ? errno : EIO;
  close(done);
  sync_folder(data_dir);
  return error;
}

// Staging folders of a move that was cut short (only while the move holds the data folder alone).
void remove_orphans(Move& m) {
  DIR* dir = opendir(m.data_dir.c_str());
  if (!dir) return;
  std::vector<std::string> orphans;
  while (const dirent* e = readdir(dir))
    if (std::strncmp(e->d_name, ".migration.", 11) == 0) orphans.push_back(m.data_dir + "/" + e->d_name);
  closedir(dir);
  for (const auto& orphan : orphans) {
    struct stat st{};
    if (lstat(orphan.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
    std::error_code ec;
    std::filesystem::remove_all(orphan, ec);
    m.note("removed %s, left by a move that was cut short%s", orphan.c_str(), ec ? " (not all of it)" : "");
  }
}

}  // namespace

int run(const char* old_arg, const char* data_arg, const char* marker, const std::vector<const char*>& extra_entries) {
  Move m;
  m.entries.assign(std::begin(kEntries), std::end(kEntries));
  m.entries.insert(m.entries.end(), extra_entries.begin(), extra_entries.end());
  m.old_dir = trimmed(old_arg);
  m.data_dir = trimmed(data_arg);
  const std::string data_real = real(m.data_dir);
  const auto open_log = [&] { m.log = std::fopen((m.data_dir + "/migration.log").c_str(), "ae"); };
  if (access(marker, F_OK) == 0) {
    // Moved already: only a staging folder left by a move cut short goes, if no game uses the data now.
    FolderLock data_lock(m.data_dir);
    if (data_lock.fd >= 0 && !data_lock.busy && !data_lock.error) { open_log(); remove_orphans(m); }
    return kDone;
  }
  // A folder of the old folder that holds the data folder (kept below, never moved).
  const auto holds_data = [&](const std::string& from, const struct stat& st) {
    const std::string place = S_ISDIR(st.st_mode) ? real(from) : std::string();
    return !place.empty() && !data_real.empty() && within(data_real, place);
  };
  const auto moves = [&](const char* entry) {
    const std::string from = m.old_dir + "/" + entry;
    struct stat st{};
    if (lstat(from.c_str(), &st) == 0 && holds_data(from, st)) return false;
    return holds_something(from);
  };
  bool anything = false;
  for (const char* entry : m.entries) anything = anything || moves(entry);
  if (!anything) {
    // Nothing to move: the game starts whatever this drive allows. A marker that cannot be written is
    // looked for again next time, which costs nothing.
    if (const int error = write_marker(marker, m.old_dir, m.data_dir))
      std::fprintf(stderr, "data move: nothing to move from %s; could not write %s: %s\n", m.old_dir.c_str(), marker,
                   std::strerror(error));
    return kDone;
  }

  open_log();
  const auto lock_failed = [&](const std::string& folder, int error) {
    m.note("nothing moved: could not lock %s (%s)", folder.c_str(), std::strerror(error));
    std::printf("Nucleus Unlocked could not lock %s (%s). Check folder access and file locking, then start "
                "Nucleus Unlocked again.\n", folder.c_str(), std::strerror(error));
    return kFailed;
  };
  // The old folder and the data folder alone: no game from the old folder, none of another copy that keeps
  // its data here.
  // The data folder is locked only once the old folder is held: two starts of one folder that each locked
  // both before looking could each find the other's lock, and neither moved.
  FolderLock old_lock(m.old_dir);
  if (old_lock.busy) {
    m.note("nothing moved: a game started from %s is running; it moves once that game is closed", m.old_dir.c_str());
    return kFolderInUse;
  }
  if (old_lock.error) return lock_failed(m.old_dir, old_lock.error);
  FolderLock data_lock(m.data_dir);
  if (data_lock.busy) {
    m.note("nothing moved: a game of another copy that keeps its data in %s is running; it moves once that game "
           "is closed", m.data_dir.c_str());
    return kDataInUse;
  }
  if (data_lock.error) return lock_failed(m.data_dir, data_lock.error);
  if (access(marker, F_OK) == 0) return kDone;   // moved already, by another start just before this one
  remove_orphans(m);

  m.note("moving the data of %s to %s", m.old_dir.c_str(), m.data_dir.c_str());
  std::string running;
  if (program_running_from(m.old_dir, running)) {
    m.note("nothing moved: %s is running from the old folder; it moves once that program is closed", running.c_str());
    return kFolderInUse;
  }
  std::string staging = m.data_dir + "/.migration.XXXXXX";
  if (!mkdtemp(staging.data())) {
    m.fail(m.data_dir, errno);
    std::printf("%s\n", m.plain().c_str());
    return kFailed;
  }
  m.staging = staging;
  for (const char* entry : m.entries) {
    const std::string from = m.old_dir + "/" + entry, to = m.data_dir + "/" + entry;
    struct stat st{};
    if (lstat(from.c_str(), &st) != 0) continue;
    if (holds_data(from, st)) {
      ++m.kept;
      m.note("kept %s: the data folder is inside it", from.c_str());
      continue;
    }
    m.move(from, to);
  }
  rmdir(staging.c_str());
  sync_folder(m.data_dir);
  m.note("%u moved, %u kept in the old folder, %u waiting for a later start, %u failed", m.moved, m.kept, m.deferred,
         m.failed);
  if (m.failed) {
    std::printf("%s\n", m.plain().c_str());
    return kFailed;
  }
  if (m.deferred) return kDeferred;
  // Everything moved: a marker that cannot be written only means the next start looks again and finds
  // nothing to move.
  if (const int error = write_marker(marker, m.old_dir, m.data_dir))
    m.note("could not write %s: %s", marker, std::strerror(error));
  return m.kept ? kDoneWithKept : kDone;
}

}  // namespace standalone_migration
#endif
