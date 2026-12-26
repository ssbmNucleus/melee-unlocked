// SPDX-License-Identifier: GPL-2.0-or-later
#include "net_trace_file.h"
#include <chrono>
#include <filesystem>
#include <system_error>
#include <process.h>

namespace net_trace {
namespace {

constexpr auto kBatch = std::chrono::milliseconds(500);   // rows wait this long at most for the disk
#define NET_TRACE_LOG_PREFIX "slippi: "

std::string file_name(const std::string& path) {
  const size_t slash = path.find_last_of("\\/");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

}  // namespace

std::string trace_path(const std::string& slp_path) {
  std::string base = slp_path;
  const size_t n = base.size();
  if (n >= 4 && base[n - 4] == '.' && (base[n - 3] | 0x20) == 's' && (base[n - 2] | 0x20) == 'l' && (base[n - 1] | 0x20) == 'p')
    base.resize(n - 4);
  else if (n >= 5 && base[n - 5] == '.' && (base[n - 4] | 0x20) == 's' && (base[n - 3] | 0x20) == 'l' &&
           (base[n - 2] | 0x20) == 'p' && (base[n - 1] | 0x20) == 'z')   // a compressed replay (.slpz)
    base.resize(n - 5);
  return base + ".trace";
}

std::string pending_trace_path(const std::string& replay_dir, FileId id) {
  const std::string name = "Game_unsaved_" + std::to_string(_getpid()) + "_" + std::to_string(id) + ".trace.part";
#ifdef _WIN32
  // A bare drive such as C: is rooted by the backslash.
  return replay_dir + "\\" + name;
#else
  return (std::filesystem::path(replay_dir) / name).string();
#endif
}

Writer::Writer(Log log) : log_(log), thread_([this] { run(); }) {}

Writer::~Writer() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
  }
  wake_.notify_one();
  if (thread_.joinable()) thread_.join();
}

void Writer::post(Command&& command, bool wake) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back(std::move(command));
    if (wake) urgent_ = true;
  }
  if (wake) wake_.notify_one();
}

void Writer::begin(FileId id, const std::string& replay_dir, const std::string& slp_path) {
  Command c;
  c.kind = Command::Begin; c.id = id; c.a = replay_dir; c.b = slp_path;
  post(std::move(c), true);
}
// Rows do not wake the worker: it collects them every kBatch.
void Writer::add(const Record& record) {
  Command c;
  c.kind = Command::Row; c.record = record;
  post(std::move(c), false);
}
void Writer::end(FileId id) {
  Command c;
  c.kind = Command::End; c.id = id;
  post(std::move(c), true);
}
void Writer::replay_saved(FileId id, const std::string& slp_path) {
  Command c;
  c.kind = Command::Saved; c.id = id; c.a = slp_path;
  post(std::move(c), true);
}

void Writer::wait_idle() {
  std::unique_lock<std::mutex> lock(mutex_);
  urgent_ = true;
  wake_.notify_one();
  idle_.wait(lock, [this] { return queue_.empty() && !busy_; });
}

void Writer::run() {
  std::deque<Command> batch;
  for (;;) {
    bool stop = false;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (queue_.empty()) { busy_ = false; idle_.notify_all(); }
      wake_.wait_for(lock, kBatch, [this] { return stop_ || urgent_; });
      urgent_ = false;
      batch.swap(queue_);
      busy_ = !batch.empty();
      stop = stop_;
    }
    for (const Command& c : batch) handle(c);
    batch.clear();
    if (file_) std::fflush(file_);
    if (stop) break;
  }
  close_file();
  for (const auto& entry : pending_) std::remove(entry.second.path.c_str());
  std::lock_guard<std::mutex> lock(mutex_);
  busy_ = false;
  idle_.notify_all();
}

void Writer::report_saved(const std::string& path, size_t rows) {
  if (!log_) return;
  char line[400];
  std::snprintf(line, sizeof line, NET_TRACE_LOG_PREFIX "session trace saved to %s (%zu rows)", file_name(path).c_str(), rows);
  log_(line);
}

void Writer::finish_file(const std::string& path, const std::string& final, size_t rows) {
  std::error_code ec;
  if (path != final) std::filesystem::rename(std::filesystem::path(path), std::filesystem::path(final), ec);
  if (!ec) report_saved(final, rows);
  else if (log_) {
    char line[400];
    std::snprintf(line, sizeof line, NET_TRACE_LOG_PREFIX "session trace left at %s (cannot rename it, error %d)", file_name(path).c_str(), ec.value());
    log_(line);
  }
}

void Writer::close_file() {
  if (!file_) return;
  std::fclose(file_);
  file_ = nullptr;
  if (rows_ == 0 || !marked_ || failed_) {
    std::remove(path_.c_str());
  } else if (!final_.empty()) {
    finish_file(path_, final_, rows_);
  } else {
    pending_.emplace(id_, Pending{std::move(path_), rows_});
  }
  id_ = 0;
  path_.clear();
  final_.clear();
  rows_ = 0;
  marked_ = false;
  failed_ = false;
}

void Writer::handle(const Command& command) {
  switch (command.kind) {
    case Command::Begin: {
      close_file();
      std::error_code ec;
      std::filesystem::create_directories(std::filesystem::path(command.a), ec);
      if (!command.b.empty()) {
        final_ = trace_path(command.b);
        path_ = final_;
      } else {
        path_ = pending_trace_path(command.a, command.id);
      }
      file_ = std::fopen(path_.c_str(), "wb");
      if (!file_) {
        if (log_) {
          char line[400];
          std::snprintf(line, sizeof line, NET_TRACE_LOG_PREFIX "cannot create session trace %s", file_name(path_).c_str());
          log_(line);
        }
        path_.clear(); final_.clear();
        return;
      }
      std::fputs(csv_header(), file_);
      id_ = command.id;
      rows_ = 0;
      marked_ = false;
      return;
    }
    case Command::Row: {
      if (!file_) return;
      char line[160];
      const size_t n = csv_row(command.record, line, sizeof line);
      if (n && std::fwrite(line, 1, n, file_) == n) ++rows_;
      if (command.record.flags & (kMark | kMarkVisual | kMarkInput | kMarkAudio | kDesync)) marked_ = true;
      return;
    }
    case Command::End:
      if (command.id == id_) close_file();
      return;
    case Command::Saved:
      if (command.id == id_ && file_) {
        if (command.a.empty()) failed_ = true;
        else if (final_.empty()) final_ = trace_path(command.a);
      } else if (auto pending = pending_.find(command.id); pending != pending_.end()) {
        if (command.a.empty()) std::remove(pending->second.path.c_str());
        else finish_file(pending->second.path, trace_path(command.a), pending->second.rows);
        pending_.erase(pending);
      }
      return;
  }
}

}  // namespace net_trace
