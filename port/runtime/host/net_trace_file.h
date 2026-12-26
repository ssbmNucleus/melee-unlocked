// Session trace file: the online tick records (net_trace.h) of one match as CSV beside the match's
// replay, "<replay name>.trace". The simulation thread only queues; a worker thread owns the file
// and writes the queued rows in batches.
//
// A match gets a replay name when the recorder writes it, so trace rows first go to a ".trace.part" file that takes the replay's name once the recorder reports it;
// a match whose replay is never written leaves no file. A trace is kept when a player marked a
// moment or a checksum disagreement was recorded, so automatically detected problems survive.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "net_trace.h"
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace net_trace {

// "replays\Game_20260101T120000.slp" gives "replays\Game_20260101T120000.trace".
std::string trace_path(const std::string& slp_path);

// The temporary trace path before the replay has a name.
std::string pending_trace_path(const std::string& replay_dir, FileId id);

class Writer {
 public:
  using Log = void (*)(const char* line);   // called on the worker thread
  explicit Writer(Log log);
  ~Writer();   // writes what is queued, closes the file, removes a trace no replay claimed
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;

  // A match starts. `slp_path` is the replay being recorded, or empty when its name is not known
  // yet (replay_saved gives it later).
  void begin(FileId id, const std::string& replay_dir, const std::string& slp_path);
  void add(const Record& record);
  // The match is over: the rest is written and the file closed.
  void end(FileId id);
  // The recorder wrote the match's replay to `slp_path`, or failed if the path is empty.
  void replay_saved(FileId id, const std::string& slp_path);
  // Blocks until everything queued so far is on disk (tests).
  void wait_idle();

 private:
  struct Command {
    enum Kind : uint8_t { Begin, Row, End, Saved } kind = Row;
    FileId id = 0;
    Record record;
    std::string a, b;
  };
  void post(Command&& command, bool wake);
  void run();
  void handle(const Command& command);
  void close_file();
  void report_saved(const std::string& path, size_t rows);
  void finish_file(const std::string& path, const std::string& final, size_t rows);

  Log log_;
  std::mutex mutex_;
  std::condition_variable wake_, idle_;
  std::deque<Command> queue_;
  bool stop_ = false, urgent_ = false, busy_ = false;
  // Worker thread only.
  FILE* file_ = nullptr;
  FileId id_ = 0;
  std::string path_;      // the file being written
  std::string final_;     // the name it must end up with; empty while the replay's name is unknown
  struct Pending { std::string path; size_t rows; };
  std::map<FileId, Pending> pending_;
  size_t rows_ = 0;
  bool failed_ = false;
  bool marked_ = false;   // a player mark or checksum disagreement keeps the file
  std::thread thread_;
};

}  // namespace net_trace
