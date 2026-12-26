// Linux build of main.cpp's crash reporting: the same melee_port_crash.txt as on Windows (the
// fault, its module and offset, the host's call stack, the recent guest functions) and the same
// dialog, from signal handlers instead of Windows' exception filters. Included from crash_report.cpp.
// SPDX-License-Identifier: GPL-2.0-or-later
#include <csignal>
#include <dlfcn.h>
#include <execinfo.h>
#ifndef __APPLE__
#include <ucontext.h>
#endif
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#ifdef __APPLE__
#include "../../mac/context_registers.h"
#else
#include <csetjmp>
#include <ctime>
#include <pthread.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#endif


// One "stack N: module+0xOFFSET" line per frame, as Windows writes them.
static void linux_stack_lines(void* const* frames, int count, FILE* f, int skip) {
  for (int i = skip; i < count; ++i) {
    Dl_info info{};
    const char* leaf = "?";
    uintptr_t offset = (uintptr_t)frames[i];
    if (dladdr(frames[i], &info) && info.dli_fname) {
      leaf = std::strrchr(info.dli_fname, '/') ? std::strrchr(info.dli_fname, '/') + 1 : info.dli_fname;
      offset = (uintptr_t)frames[i] - (uintptr_t)info.dli_fbase;
    }
    char line[400];
    std::snprintf(line, sizeof line, "stack %2d: %s+0x%llX", i - skip, leaf, (unsigned long long)offset);
    host::log("%s", line);
    if (f) std::fprintf(f, "%s\n", line);
  }
}

static void linux_crash_dialog(const char* head, bool stopped) {
  if (!g_crash_dialog) return;
  std::string text = std::string(head) + (stopped
      ? "\n\nNucleus Unlocked stopped with an error. "
      : "\n\nNucleus Unlocked crashed. ") +
      "melee_port_crash.txt and melee_port.log in the game folder describe what happened.";
  MessageBoxA(nullptr, text.c_str(), "Nucleus Unlocked", MB_ICONERROR | MB_OK);
}

// An abort the C library raises itself (memory found damaged: "malloc(): corrupted top size") can
// come while it holds its memory lock. The report below needs memory (fopen, the dialog) and waited
// forever there: the game stayed frozen on screen until the player closed it, and the report had no
// stack (a 0.9.107 Linux report, 11-09). So the crash file is written first here with system calls
// only, and the process ends within 10 s whatever the rest does. The C library's own reason is in
// the game's error output (stderr), wherever the program that started it sends that.
static volatile sig_atomic_t g_abort_note_written = 0;
// The report is claimed: by a crash (linux_crash_signal), or on Linux by host::die, an abort or the quiet
// exit while quitting (linux_claim_report).
static volatile sig_atomic_t g_linux_crash_entered = 0;
#ifndef __APPLE__
static void linux_claim_report(int exit_code);   // the first fatal event owns the report and the exit (below)
// The alarm that ends a report that hangs: SIGALRM at its default action, which ends the process, and
// not blocked on this thread, whatever the program that started the game left them at (an ignored
// SIGALRM defeated every alarm here). Each call is async-signal-safe.
static void arm_report_alarm(unsigned seconds) {
  struct sigaction dfl{};
  dfl.sa_handler = SIG_DFL;
  sigemptyset(&dfl.sa_mask);
  sigaction(SIGALRM, &dfl, nullptr);
  sigset_t alrm;
  sigemptyset(&alrm);
  sigaddset(&alrm, SIGALRM);
  pthread_sigmask(SIG_UNBLOCK, &alrm, nullptr);
  alarm(seconds);
}
#endif
static void abort_put(int fd, const char* s) { if (write(fd, s, std::strlen(s)) < 0) {} }
static void abort_put_number(int fd, unsigned long long v, int base, int width) {
  char b[32]; int n = 0;
  do { b[n++] = "0123456789ABCDEF"[v % (unsigned)base]; v /= (unsigned)base; } while (v && n < 31);
  while (n < width && n < 31) b[n++] = ' ';
  char out[32]; for (int i = 0; i < n; ++i) out[i] = b[n - 1 - i]; out[n] = 0;
  abort_put(fd, out);
}
void linux_abort_note() {
#ifdef __APPLE__
  alarm(10);   // a report that waits on the C library's memory lock ends here (SIGALRM ends the process)
#else
  // The first fatal event owns the file. After a crash (the replay's save can abort: the C library's
  // heap check after a crash that damaged memory) or another thread's host::die, the report is left
  // alone. An abort goes on to host::die (report_unhandled), hence its exit code.
  linux_claim_report(host::kDieExit);
  arm_report_alarm(10);   // a report that waits on the C library's memory lock ends here (SIGALRM ends the process)
#endif
  const int fd = open("melee_port_crash.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return;
  abort_put(fd, "FATAL: the game stopped itself (abort), version " MELEE_PORT_VERSION "\n");
  void* frames[48];
  const int count = backtrace(frames, 48);   // loaded at start (linux_install_crash_handlers): no memory needed now
  for (int i = 1; i < count; ++i) {
    Dl_info info{};
    const char* leaf = "?";
    uintptr_t offset = (uintptr_t)frames[i];
    if (dladdr(frames[i], &info) && info.dli_fname) {
      leaf = std::strrchr(info.dli_fname, '/') ? std::strrchr(info.dli_fname, '/') + 1 : info.dli_fname;
      offset = (uintptr_t)frames[i] - (uintptr_t)info.dli_fbase;
    }
    abort_put(fd, "stack "); abort_put_number(fd, (unsigned long long)(i - 1), 10, 2); abort_put(fd, ": ");
    abort_put(fd, leaf); abort_put(fd, "+0x"); abort_put_number(fd, offset, 16, 0); abort_put(fd, "\n");
  }
  abort_put(fd, "the C library's reason, if it gave one, is on the game's error output (stderr)\n");
  close(fd);
  g_abort_note_written = 1;
}

// A call through a bad pointer (a broken mod's, or the game-call test kind) stops at an address
// with no code. The C library's backtrace reads the instruction bytes there (to tell a signal
// return apart), faulted inside the handler, and the process ended with a report of one line: no
// stack, no guest trace, no CRASH line in the log. So the stack is walked only from code that can be
// read, which the kernel answers without a fault. Otherwise the walk starts at the caller, whose
// return address the call left on top of the stack, as Windows' does (unwind_one there): a null
// pointer too (address 0 is never readable; the plain walk stopped there, at the handler's own
// frames). A kernel or sandbox that refuses the question (anything but EFAULT) gets the walk as
// before. macOS is unchanged.
#ifndef __APPLE__
static bool crash_can_read(const void* p, size_t n) {
  char buffer[16];
  iovec local{buffer, n < sizeof buffer ? n : sizeof buffer};
  iovec remote{const_cast<void*>(p), local.iov_len};
  const int saved = errno;
  const bool readable = process_vm_readv(getpid(), &local, 1, &remote, 1, 0) >= 0 || errno != EFAULT;
  errno = saved;
  return readable;
}
// Whether an address is in an executable mapping of this process, from /proc/self/maps read with
// system calls only (each line starts "low-high perms"): 1 yes, 0 no, -1 the list cannot be read.
static int crash_executable(uintptr_t address) {
  const int saved = errno;
  const int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
  if (fd < 0) { errno = saved; return -1; }
  const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  char chunk[1024], head[64];   // head: a line's start, up to the space after its permissions
  size_t used = 0;
  int spaces = 0, result = 0;
  bool rest = false;   // past the head: the rest of the line (the offset, the device, the path) is skipped
  for (bool more = true; more && result == 0;) {
    const ssize_t n = read(fd, chunk, sizeof chunk);
    if (n < 0 && errno == EINTR) continue;
    more = n > 0;
    for (ssize_t i = 0; i < n && result == 0; ++i) {
      const char c = chunk[i];
      if (c == '\n') { used = 0; spaces = 0; rest = false; continue; }
      if (rest) continue;
      if (used < sizeof head) head[used++] = c;
      if (c != ' ' || ++spaces < 2) continue;
      rest = true;
      uintptr_t lo = 0, hi = 0;
      size_t k = 0;
      while (k < used && digit(head[k]) >= 0) lo = lo << 4 | (uintptr_t)digit(head[k++]);
      if (k >= used || head[k++] != '-') continue;
      while (k < used && digit(head[k]) >= 0) hi = hi << 4 | (uintptr_t)digit(head[k++]);
      if (k + 4 >= used || head[k] != ' ') continue;
      if (address >= lo && address < hi) result = head[k + 3] == 'x' ? 1 : 2;   // 2: mapped, not executable
    }
  }
  close(fd);
  errno = saved;
  return result == 1 ? 1 : 0;
}
// A fault while the stack is walked from the caller returns here (linux_crash_signal): the walk ends,
// the report goes on.
static sigjmp_buf g_walk_guard;
static volatile sig_atomic_t g_walk_guarded = 0;
#endif
// The stack lines to write: the walk, or (no code at the fault) a note and the walk from the caller.
// *cut: that walk met a fault and stopped there.
static int crash_stack_frames(ucontext_t* uc, uintptr_t rip, void** frames, int max, int fd, bool* cut) {
  *cut = false;
#ifndef __APPLE__
  if (!crash_can_read((const void*)rip, 16)) {
    abort_put(fd, "no code at the fault (a call through a bad pointer); the stack from its caller:\n");
    const uintptr_t sp = uc ? (uintptr_t)uc->uc_mcontext.gregs[REG_RSP] : 0;
    if (!sp || !crash_can_read((const void*)sp, sizeof(void*))) return 0;
    const uintptr_t caller = *(const uintptr_t*)sp;
    // The walk goes through the signal frame to the stopped thread's registers, which are set here as
    // if the bad call had returned at once (the caller's address, the stack above it), then put back.
    // It reads the code and the unwind tables at each frame, so it starts only from a caller in an
    // executable mapping (one whose list cannot be read: from code that can be read); else the caller
    // alone. A damaged stack further up (a return address with no code) can still fault inside it: the
    // walk then ends there, with the frames it has, and the report goes on (it had ended the process,
    // with no stack, no log lines and no replay). The handler's own frames come first and are dropped.
    const int executable = crash_executable(caller);
    if (executable > 0 || (executable < 0 && crash_can_read((const void*)caller, 16))) {
      greg_t* const reg = uc->uc_mcontext.gregs;
      const greg_t stopped_rip = reg[REG_RIP], stopped_rsp = reg[REG_RSP];
      for (int i = 0; i < max; ++i) frames[i] = nullptr;
      reg[REG_RIP] = (greg_t)caller;
      reg[REG_RSP] = (greg_t)(sp + sizeof(void*));
      int count = 0;
      if (sigsetjmp(g_walk_guard, 1) == 0) {   // the signal mask too: back as it is now after a fault
        sigset_t faults, before;
        sigemptyset(&faults);
        for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaddset(&faults, s);
        g_walk_guarded = 1;
        pthread_sigmask(SIG_UNBLOCK, &faults, &before);   // a fault in the walk reaches the handler, not the kernel's default
        count = backtrace(frames, max);   // loaded at start (linux_install_crash_handlers)
        pthread_sigmask(SIG_SETMASK, &before, nullptr);
        g_walk_guarded = 0;
      } else {
        g_walk_guarded = 0;
        *cut = true;
        count = 0;
        while (count < max && frames[count]) ++count;   // the frames it had: backtrace fills them in order
      }
      reg[REG_RIP] = stopped_rip;
      reg[REG_RSP] = stopped_rsp;
      int first = 0;
      while (first < count && (uintptr_t)frames[first] != caller) ++first;
      if (first < count) {
        for (int i = first; i < count; ++i) frames[i - first] = frames[i];
        return count - first;
      }
    }
    frames[0] = (void*)caller;
    return 1;
  }
#else
  (void)uc; (void)rip; (void)fd;
#endif
  return backtrace(frames, max);   // loaded at start (linux_install_crash_handlers)
}

#ifndef __APPLE__
static pid_t crash_thread_id() { return (pid_t)syscall(SYS_gettid); }

// Linux writes the report as Windows does (crash_report.cpp): the text first, then the crashed match's
// replay within a limit of its own, then the log lines. The replay is saved on a thread of its own,
// waiting from the start (linux_install_crash_handlers), so that the report can stop waiting for it:
// saving takes the heap, the log's lock and the disk, any of which the thread that crashed may hold. A
// save that hangs never costs the report. The limit is Windows' (kReplayLimit there).
constexpr int kReplayLimitMs = 15000;
static sem_t g_replay_wake;
static volatile sig_atomic_t g_replay_ready = 0, g_replay_done = 0;
static volatile pid_t g_replay_thread = 0;
static int g_replay_sig = 0;
static siginfo_t* g_replay_si = nullptr;
static void* g_replay_uc = nullptr;
// The save can throw (the whole replay is put together in memory first: std::bad_alloc). Nothing it
// throws leaves here, as Windows' save_replay catches it: an exception on the replay's thread went on to
// std::terminate, whose "FATAL" report replaced the crash's.
static void save_replay(int sig, siginfo_t* si, void* uc) {
  try {
    g_game_hooks.replay(sig, si, uc);
  } catch (...) {
  }
}
static void* replay_main(void*) {
  g_replay_thread = crash_thread_id();
  while (sem_wait(&g_replay_wake) != 0) {}   // a signal interrupted the wait: wait again
  save_replay(g_replay_sig, g_replay_si, g_replay_uc);
  __atomic_store_n(&g_replay_done, 1, __ATOMIC_SEQ_CST);
  return nullptr;
}
// The game's part saves the match's replay for a fault in the game's own code. False when the limit
// passed first. With no thread for it, it is saved here, with only the alarm as its limit.
static bool replay_step(int sig, siginfo_t* si, void* uc) {
  if (!g_game_hooks.replay) return true;   // no game library yet: no match
  if (!g_replay_ready) {
    save_replay(sig, si, uc);
    return true;
  }
  g_replay_sig = sig; g_replay_si = si; g_replay_uc = uc;
  sem_post(&g_replay_wake);   // async-signal-safe, and the thread it wakes sees the three stores above
  timespec start{}, now{};
  clock_gettime(CLOCK_MONOTONIC, &start);
  for (;;) {
    if (__atomic_load_n(&g_replay_done, __ATOMIC_SEQ_CST)) return true;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if ((now.tv_sec - start.tv_sec) * 1000LL + (now.tv_nsec - start.tv_nsec) / 1000000 >= kReplayLimitMs) return false;
    const timespec tick{0, 5 * 1000 * 1000};
    nanosleep(&tick, nullptr);
  }
}
#endif

#ifndef __APPLE__
static volatile pid_t g_linux_crash_thread = 0;   // the thread that claimed the report, and writes it
static volatile sig_atomic_t g_linux_crash_sig = 0;   // a crash's signal, which the process ends on (0: not a crash's)
static volatile sig_atomic_t g_linux_claim_exit = 0;  // a claim without a signal: its exit (host::die's 70, quitting's 0)
// The process ends as the report's owner says: on the crash's signal, or with the fatal error's code.
static void linux_end_as_claimed() {
  const int sig = g_linux_crash_sig;
  if (!sig) _exit(g_linux_claim_exit);
  signal(sig, SIG_DFL);
  sigset_t only;
  sigemptyset(&only);
  sigaddset(&only, sig);
  pthread_sigmask(SIG_UNBLOCK, &only, nullptr);
  raise(sig);
  _exit(128 + sig);
}
// host::die's dialog waits for the player's OK as Windows' does, up to Windows' 10 minutes (kDialog in
// wait_for_report there): once its report's text is written, its thread sets the alarm to that and
// marks it here, so a crash waiting on another thread no longer ends the game 10 s into the dialog.
constexpr unsigned kDieDialogSeconds = 10 * 60;
static volatile sig_atomic_t g_linux_die_dialog = 0;
// A fatal event on a thread that does not own the report never touches it. The replay's thread marks
// its step done (a save that failed), and the thread waits for the owner to end the process: a crash's
// owner within its alarms; host::die's, which arms none until its dialog, within the 10 s armed here (a
// fault that holds the heap's lock would otherwise stop host::die's report and its exit for good), or
// its dialog's 10 minutes. The mark is read after the 10 s are armed and the die sets it before its own
// alarm, so whichever comes last, a waiter never shortens the dialog's alarm.
static void linux_wait_for_owner(pid_t self) {
  if (self == g_replay_thread) __atomic_store_n(&g_replay_done, 1, __ATOMIC_SEQ_CST);
  if (!g_linux_crash_sig) {
    arm_report_alarm(10);
    if (__atomic_load_n(&g_linux_die_dialog, __ATOMIC_SEQ_CST)) arm_report_alarm(kDieDialogSeconds);
  }
  for (;;) pause();
}
// The first fatal event owns the report and the exit, as on Windows (claim_report there): a crash
// (linux_crash_signal), host::die (die_report), an abort (linux_abort_note) or the quiet exit while
// quitting (report_unhandled), with the same atomic exchange, its thread recorded. This returns on the
// thread that claims it now, and on a thread that holds a claim of its own without a signal (an abort's
// note, then host::die on that thread); that thread goes on to its own exit. On a crash's own thread (a
// fatal error in the report's later steps) the process ends now, on the crash's signal. Every other
// thread waits, a later crash included (linux_crash_signal).
static void linux_claim_report(int exit_code) {
  const pid_t self = crash_thread_id();
  if (!__atomic_exchange_n(&g_linux_crash_entered, 1, __ATOMIC_SEQ_CST)) {
    g_linux_claim_exit = exit_code;
    g_linux_crash_thread = self;
    return;
  }
  if (self == g_linux_crash_thread) {
    if (!g_linux_crash_sig) return;
    linux_end_as_claimed();
  }
  linux_wait_for_owner(self);
}
// The four signals' names, as the C library's English text has them. strsignal looks the text up in
// the message catalog (a lock, and memory in a locale other than C), before the alarm was set.
static const char* crash_signal_name(int sig) {
  switch (sig) {
    case SIGSEGV: return "Segmentation fault";
    case SIGBUS: return "Bus error";
    case SIGILL: return "Illegal instruction";
    case SIGFPE: return "Floating point exception";
    default: return "signal";
  }
}
#endif
static void linux_crash_signal(int sig, siginfo_t* si, void* uc_void) {
  ::gx::cache_store::freeze();   // first (async-signal-safe): no cache save starts or lands from here on
#ifdef __APPLE__
  if (g_linux_crash_entered) { signal(sig, SIG_DFL); raise(sig); return; }
  g_linux_crash_entered = 1;
#else
  // The first fatal event owns the report, as on Windows: a crash, or host::die, an abort or the quiet
  // exit (linux_claim_report). A later fault on another thread waits for the owner to end the process
  // (linux_wait_for_owner). A fault in the replay's save ends that step at once (Windows catches it
  // there). A fault in the walk from the caller ends the walk (crash_stack_frames). Any other fault
  // inside the report itself ends the process now: a crash's on its signal, host::die's or an abort's
  // with its code, as Windows ends it with the first one's.
  if (__atomic_exchange_n(&g_linux_crash_entered, 1, __ATOMIC_SEQ_CST)) {
    const pid_t self = crash_thread_id();
    if (self != g_linux_crash_thread) linux_wait_for_owner(self);
    if (g_walk_guarded) siglongjmp(g_walk_guard, 1);
    if (!g_linux_crash_sig) linux_end_as_claimed();
    signal(sig, SIG_DFL); raise(sig); return;
  }
  g_linux_crash_thread = crash_thread_id();
  g_linux_crash_sig = sig;
  // The alarm first: from here the process ends within 10 s whatever the rest does. Nothing before it
  // can block (dladdr takes the loader's lock, which another thread inside dlopen may hold).
  arm_report_alarm(10);
#endif
  ucontext_t* uc = static_cast<ucontext_t*>(uc_void);
#ifdef __APPLE__
  const uintptr_t rip = uc ? (uintptr_t)mac_or_linux_rip(uc) : 0;
#else
  const uintptr_t rip = uc ? (uintptr_t)uc->uc_mcontext.gregs[REG_RIP] : 0;
#endif
  Dl_info info{};
  const char* module = "?";
  uintptr_t offset = rip;
  if (rip && dladdr((void*)rip, &info) && info.dli_fname) {
    module = std::strrchr(info.dli_fname, '/') ? std::strrchr(info.dli_fname, '/') + 1 : info.dli_fname;
    offset = rip - (uintptr_t)info.dli_fbase;
  }
  char head[512];
#ifdef __APPLE__
  const char* const signal_name = strsignal(sig);
#else
  const char* const signal_name = crash_signal_name(sig);
#endif
  std::snprintf(head, sizeof head, "CRASH: signal %d (%s) at %p (%s+0x%llX), address %p, version %s", sig, signal_name,
                (void*)rip, module, (unsigned long long)offset, si ? si->si_addr : nullptr, MELEE_PORT_VERSION);
  // A fault inside the C library's memory code (a 0.9.110 report: libc.so.6, mid start) leaves its memory
  // lock held or its lists damaged, and fopen needs both: the handler died there and the report came with
  // no crash file and no stack. So the file is written with system calls first, as linux_abort_note does,
  // and the process ends within 10 s whatever the rest does (Linux: the alarm set as the report was
  // claimed; the replay's step below has its own).
#ifdef __APPLE__
  alarm(10);
#endif
  {
    const int fd = open("melee_port_crash.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
      abort_put(fd, head); abort_put(fd, "\n");
      void* frames[48];
      bool cut = false;
      const int count = crash_stack_frames(uc, rip, frames, 48, fd, &cut);
      for (int i = 0; i < count; ++i) {
        Dl_info fi{};
        const char* leaf = "?";
        uintptr_t at = (uintptr_t)frames[i];
        if (dladdr(frames[i], &fi) && fi.dli_fname) {
          leaf = std::strrchr(fi.dli_fname, '/') ? std::strrchr(fi.dli_fname, '/') + 1 : fi.dli_fname;
          at = (uintptr_t)frames[i] - (uintptr_t)fi.dli_fbase;
        }
        abort_put(fd, "stack "); abort_put_number(fd, (unsigned long long)i, 10, 2); abort_put(fd, ": ");
        abort_put(fd, leaf); abort_put(fd, "+0x"); abort_put_number(fd, at, 16, 0); abort_put(fd, "\n");
      }
      if (cut) abort_put(fd, "the walk from the caller stopped at a fault (the stack above it is damaged)\n");
      close(fd);
    }
  }
#ifndef __APPLE__
  // The text is on disk. Then the crashed match's replay, within its limit (the alarm moved past it),
  // then the rest within 10 s as before.
  host::mark_dying();   // a crashing process: from here a wait for a file still being written is short
  alarm(kReplayLimitMs / 1000 + 5);
  const bool replay_in_time = replay_step(sig, si, uc_void);
  alarm(10);
#endif
  host::log("%s", head);
#ifndef __APPLE__
  if (!replay_in_time) {
    const char* named = nullptr;
    unsigned closing = 0;
    if (g_game_hooks.replay_closing && g_game_hooks.replay_closing(&named, &closing))
      host::log("crash report: the match's replay is saved (%s); closing its file had taken %u s, and the report "
                "did not wait for the close", named, closing);
    else
      host::log("crash report: the match's replay was not saved within %d s; the report did not wait for it",
                kReplayLimitMs / 1000);
  }
  if (g_game_hooks.notes) g_game_hooks.notes(sig, si, uc_void);   // a fault in the game's own code: its lines
#endif
  host::log_flush();
  linux_crash_dialog(head, false);

  signal(sig, SIG_DFL);
  raise(sig);
}

#ifndef __APPLE__
// A stack for signals on every thread, as the main thread has (linux_install_crash_handlers). A thread
// out of stack cannot run the handler on its own stack, so without one the kernel ended the process with
// no report at all (the worker-overflow test kind did). Threads start through pthread_create, std::thread's
// and SDL's too, and the program's own pthread_create below is the one every library it loads gets (the
// dynamic linker looks in the program first). It starts the thread on a function that gives it its
// stack for signals, then runs the thread's own; the stack is freed as the thread ends.
namespace {
constexpr size_t kSignalStack = 1 << 16;   // the main thread's size
struct ThreadStart { void* (*start)(void*); void* arg; };
pthread_key_t g_signal_stack_key;
pthread_once_t g_signal_stack_once = PTHREAD_ONCE_INIT;
bool g_signal_stack_key_made = false;
size_t page_bytes() {
  const long page = sysconf(_SC_PAGESIZE);
  return page > 0 ? (size_t)page : 4096;
}
void free_signal_stack(void* mapping) {   // the key's destructor, as the thread ends
  stack_t off{};
  off.ss_flags = SS_DISABLE;
  sigaltstack(&off, nullptr);
  munmap(mapping, page_bytes() + kSignalStack);
}
void make_signal_stack_key() { g_signal_stack_key_made = pthread_key_create(&g_signal_stack_key, free_signal_stack) == 0; }
// The calling thread's stack for signals, above a guard page: a handler that ran past its end stops there.
void give_thread_signal_stack() {
  pthread_once(&g_signal_stack_once, make_signal_stack_key);
  if (!g_signal_stack_key_made) return;
  const size_t page = page_bytes();
  void* mapping = mmap(nullptr, page + kSignalStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
  if (mapping == MAP_FAILED) return;
  mprotect(mapping, page, PROT_NONE);
  stack_t ss{};
  ss.ss_sp = static_cast<char*>(mapping) + page;
  ss.ss_size = kSignalStack;
  if (sigaltstack(&ss, nullptr) != 0) {
    munmap(mapping, page + kSignalStack);
  } else if (pthread_setspecific(g_signal_stack_key, mapping) != 0) {
    free_signal_stack(mapping);
  }
}
void* start_with_signal_stack(void* p) {
  const ThreadStart start = *static_cast<ThreadStart*>(p);
  std::free(p);
  give_thread_signal_stack();
  return start.start(start.arg);
}
}  // namespace
extern "C" __attribute__((visibility("default"))) int pthread_create(pthread_t* thread, const pthread_attr_t* attr,
                                                                       void* (*start)(void*), void* arg) noexcept {
  using Create = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
  static const Create next = reinterpret_cast<Create>(dlsym(RTLD_NEXT, "pthread_create"));
  if (!next) return EAGAIN;
  auto* s = static_cast<ThreadStart*>(std::malloc(sizeof(ThreadStart)));
  if (!s) return next(thread, attr, start, arg);   // no memory for the note: the thread starts without one
  *s = ThreadStart{start, arg};
  const int result = next(thread, attr, start_with_signal_stack, s);
  if (result != 0) std::free(s);
  return result;
}
#endif

void linux_install_crash_handlers() {
  // An alternate stack, so a stack overflow can still be reported.
  static std::vector<uint8_t> alt(1 << 16);
  stack_t ss{};
  ss.ss_sp = alt.data(); ss.ss_size = alt.size();
  sigaltstack(&ss, nullptr);
  struct sigaction sa{};
  sa.sa_sigaction = linux_crash_signal;
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&sa.sa_mask);
  for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(sig, &sa, nullptr);
  void* warm[4];
  backtrace(warm, 4);   // its first call loads libgcc_s, which needs memory: done now, not in a crash
#ifndef __APPLE__
  // The replay's thread, waiting from the start (with its own stack for signals, as every thread has).
  pthread_t replay{};
  const int failed = sem_init(&g_replay_wake, 0, 0) != 0 ? errno : pthread_create(&replay, nullptr, replay_main, nullptr);
  if (!failed) {
    pthread_detach(replay);
    g_replay_ready = 1;
  } else {
    host::log("crash report: no replay thread (error %d); a crashed match's replay is saved without a time limit", failed);
  }
#endif
}

static void throw_stack_lines(FILE*) {}
static volatile LONG g_throw_frozen = 0;

// host::die: the same report without a signal.
void die_report(const char* message) {
#ifndef __APPLE__
  // The first fatal event owns the file and the exit (linux_claim_report). After a crash (the replay's
  // save may end here) or another thread's fatal error, the report is left alone. Claimed here, a crash
  // on another thread that comes while this report is written waits, and this thread goes on to
  // host::die's exit (70), as on Windows.
  linux_claim_report(host::kDieExit);
#endif
  if (g_abort_note_written) return;   // an abort: its file is written (linux_abort_note); nothing here may need memory
  char head[640];
  std::snprintf(head, sizeof head, "FATAL: %s, version %s", message, MELEE_PORT_VERSION);
  if (FILE* f = std::fopen("melee_port_crash.txt", "w")) {
    std::fprintf(f, "%s\n", head);
    test_die_report_open();   // the die-crash test kind: a crash on another thread now
    void* frames[48];
    const int count = backtrace(frames, 48);
    linux_stack_lines(frames, count, f, 1);
    std::fclose(f);
  }
#ifndef __APPLE__
  // The text is on disk. The dialog waits for the player's OK, as on Windows, up to its 10 minutes: a
  // crash waiting on another thread then no longer ends the game on its 10 s alarm while the dialog is
  // up (the game window closed under it, and the exit was SIGALRM's, not 70). Tests:
  // MELEE_TEST_DIALOG_DELAY_MS=N stands in for a dialog the player answers after N ms, in a run that
  // shows none.
  const char* answered = host::test_env::getenv("MELEE_TEST_DIALOG_DELAY_MS");
  if (g_crash_dialog || answered) {
    __atomic_store_n(&g_linux_die_dialog, 1, __ATOMIC_SEQ_CST);
    arm_report_alarm(kDieDialogSeconds);
  }
  if (answered) {
    std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(answered)));
    return;
  }
#endif
  linux_crash_dialog(head, true);
}
