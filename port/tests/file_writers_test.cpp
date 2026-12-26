// Whether another program still writes a file (port/app/file_writers.h), and when replay playback stops
// waiting for a recording with no Game End (port/app/replay_recording_wait.h), on a fake clock and a
// fake writer check, then the real check on files this test holds open.
#include "file_writers.h"
#include "replay_recording_wait.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using file_writers::Writer;
using replay_file::RecordingWait;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

static void write_file(const fs::path& path, size_t bytes) {
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  f << std::string(bytes, 'x');
}
static void grow(const fs::path& path) {
  std::ofstream f(path, std::ios::binary | std::ios::app);
  f << "more";
}

static Writer g_answer = Writer::Unknown;
static Writer fake_probe(const fs::path&) { return g_answer; }

// The recording at `path` was just written; it grows once more at t0 + 1 (seen there), so every later
// quiet time is measured from that look on the fake clock.
static void start(RecordingWait& wait, const fs::path& path, double t0) {
  write_file(path, 100);
  wait.over(path.u8string(), t0, fake_probe);
  grow(path);
  wait.over(path.u8string(), t0 + 1.0, fake_probe);
}

int main() {
  const fs::path dir = fs::temp_directory_path() / ("mu_file_writers_test_" + std::to_string(getpid()));
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir);
  const fs::path live = dir / "Game_live.slp";
  const std::string name = live.u8string();
  const double t0 = 1000.0;

  {  // No answer about a writer (no leases, or a refused lease with no writer in sight): a minute.
    RecordingWait wait;
    g_answer = Writer::Unknown;
    start(wait, live, t0);
    check(!wait.over(name, t0 + 1.0 + 59.0, fake_probe), "unknown writer, 59 s without growth: still waiting");
    check(wait.over(name, t0 + 1.0 + 60.0, fake_probe), "unknown writer, 60 s without growth: over");
    check(std::strstr(wait.reason(), "60 s") != nullptr, std::string("its reason names the minute: ") + wait.reason());
    check(wait.over(name, t0 + 1.0 + 60.1, fake_probe), "and stays over");
  }
  {  // Growth starts the minute again.
    RecordingWait wait;
    g_answer = Writer::Unknown;
    start(wait, live, t0);
    grow(live);
    check(!wait.over(name, t0 + 31.0, fake_probe), "it grew at 30 s: waiting");
    check(!wait.over(name, t0 + 31.0 + 59.0, fake_probe), "59 s after that growth: still waiting");
    check(wait.over(name, t0 + 31.0 + 60.0, fake_probe), "60 s after that growth: over");
  }
  {  // A writer that holds it open (a live broadcast, paused): waited for however long.
    RecordingWait wait;
    g_answer = Writer::Present;
    start(wait, live, t0);
    bool over = false;
    for (double t = t0 + 2.0; t < t0 + 3600.0 && !over; t += 1.0) over = wait.over(name, t, fake_probe);
    check(!over, "a writer still has it open: still waiting after an hour without growth");
    // ... until the file is gone.
    fs::remove(live);
    check(wait.over(name, t0 + 3601.0, fake_probe), "the file was removed: over");
    check(std::strstr(wait.reason(), "removed") != nullptr, std::string("its reason: ") + wait.reason());
  }
  {  // Nothing writes it: over after 3 s.
    RecordingWait wait;
    g_answer = Writer::Absent;
    start(wait, live, t0);
    check(!wait.over(name, t0 + 1.0 + 2.5, fake_probe), "no writer, 2.5 s without growth: waiting");
    check(wait.over(name, t0 + 1.0 + 3.5, fake_probe), "no writer, 3.5 s without growth: over");
  }
  {  // A file whose size cannot be read is no growth; one that never existed ends at once.
    RecordingWait wait;
    g_answer = Writer::Unknown;
    check(wait.over((dir / "missing.slp").u8string(), t0, fake_probe), "a recording that is not there: over");
    start(wait, live, t0);
    check(!wait.over(name, t0 + 2.0, fake_probe), "another path forgets the last one");
  }

  // The real check, on a file this program holds open.
  const fs::path file = dir / "Game_held.slp";
  write_file(file, 4096);
  {
    std::ofstream writer(file, std::ios::binary | std::ios::app);
    check(file_writers::probe(file) == Writer::Present, "a file open for writing has a writer");
    file_writers::Hold hold(file, 0.0);
    check(!hold.ok(), "a file open for writing is not held");
    check(!hold.remove() && fs::exists(file), "and not removed");
  }
  const Writer after = file_writers::probe(file);
  check(after != Writer::Present, "closed, it has none");
  if (after == Writer::Absent) {   // Windows, and Linux where leases work here
    file_writers::Hold hold(file, 3600.0);
    check(hold.ok(), "closed, it is held (no quiet time needed where the writer can be told)");
    std::vector<uint8_t> bytes;
    check(hold.read(bytes) && bytes.size() == 4096, "read through the hold");
    check(hold.unchanged(), "unchanged while held");
    check(hold.remove() && !fs::exists(file), "removed through the hold");
  } else {
    std::printf("SKIP no writer check on this filesystem: holding by quiet time only\n");
  }
#ifdef __linux__
  {  // Linux: the descriptors /proc shows, and a file that is not the one held.
    write_file(file, 64);
    struct stat st{};
    stat(file.c_str(), &st);
    const int reader = open(file.c_str(), O_RDONLY | O_CLOEXEC);
    check(!file_writers::writer_visible(st.st_dev, st.st_ino), "a descriptor open for reading is no writer");
    const int writer = open(file.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC);
    check(file_writers::writer_visible(st.st_dev, st.st_ino), "a descriptor open for writing is seen in /proc");
    close(writer);
    close(reader);

    file_writers::Hold hold(file, 0.0);
    const fs::path other = dir / "other";
    write_file(other, 64);
    fs::rename(other, file);   // another file under the held name
    check(!hold.unchanged() && !hold.remove(), "another file under the name is not removed");
    check(fs::exists(file) && fs::file_size(file) == 64, "and is still there");
    bool aside = false;
    for (const auto& e : fs::directory_iterator(dir)) aside |= e.path().filename().string().find(".removing") != std::string::npos;
    check(!aside, "nothing left set aside");

    const fs::path link = dir / "link.slp";
    fs::create_symlink(file, link);
    check(!file_writers::Hold(link, 0.0).ok(), "a symbolic link is never held");
  }
#endif
  fs::remove_all(dir, ec);
  std::printf("%s\n", g_failures ? "FAILED" : "all passed");
  return g_failures ? 1 : 0;
}
