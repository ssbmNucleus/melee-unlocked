// Crash reporting for melee_source: the unhandled-exception filter and the reporter thread that writes
// the report, the throw capture, the report host::die writes and the
// MELEE_TEST_CRASH hook. main.cpp installs it (crash_install) and reaches the file-statics through the
// setters at the end.
// SPDX-License-Identifier: GPL-2.0-or-later
#define NOMINMAX
#include "host_state_observers.h"
#include "host_diagnostics.h"
#include "crash_report.h"
#include "test_env.h"
#include <windows.h>
#include <dbghelp.h>
#ifdef _WIN32
#include <winternl.h>
#include <psapi.h>
#endif
#include "host_events.h"
#include "host_exit.h"
#include "host_log.h"
#include "host_memory.h"
#include "pipeline_cache_store.h"
#include "product_identity.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#ifndef MELEE_PORT_VERSION
#define MELEE_PORT_VERSION "dev"
#endif

// Crash report: a native crash used to close the console with nothing on screen. An unhandled
// exception now leaves melee_port_crash.txt (exception, thread, call stack, last guest functions), a
// minidump, the same lines in melee_port.log, and a dialog pointing at them when a player launched it.
static bool g_crash_dialog = true;
static CrashGameHooks g_game_hooks{};
void crash_set_game_hooks(const CrashGameHooks& hooks) { g_game_hooks = hooks; }
// The die-crash test kind (arm_test_crash): die_report runs it once, as its report is being written.
static void (*volatile g_test_die_report_open)() = nullptr;
static void test_die_report_open() {
  if (void (*hook)() = g_test_die_report_open) {
    g_test_die_report_open = nullptr;
    hook();
  }
}

#ifdef _WIN32
// This runs in every build, so it never makes a healthy game worse: nothing decides a crash at the
// first sight of an exception (a guard page, or an overflow an overlay recovers from, goes on to the
// code that handles it). A report is written only for an exception nothing handled, from the
// unhandled-exception filter, and a report that is sometimes missing is the price of that.
//
// A crash can stop a thread that holds the heap, the log's lock or the loader's. So everything the
// report needs is set up at the start: the file paths, the buffers and the list of modules (kept as
// modules load). The text is put together without the C runtime and the files are opened with the
// system's own call (NtCreateFile takes no lock). The reporter thread, waiting from the start,
// writes it. Then, for a crash in a match, the match's replay is saved (a player cares about the
// match; the dump is for us), then the minidump, then the log lines and the dialog. The thread that
// crashed waits a bounded time for each step, then ends the process.

// ---- text in a fixed buffer ----
struct ReportText {
  char* data;
  size_t size, cap;
  ReportText& add(const char* s) {
    while (s && *s && size + 1 < cap) data[size++] = *s++;
    data[size] = 0;
    return *this;
  }
  ReportText& hex(uint64_t v, int digits) {   // upper case, at least `digits` digits
    char b[16]; int n = 0;
    do { b[n++] = "0123456789ABCDEF"[v & 15]; v >>= 4; } while (v && n < 16);
    while (n < digits && n < 16) b[n++] = '0';
    while (n && size + 1 < cap) data[size++] = b[--n];
    data[size] = 0;
    return *this;
  }
  ReportText& dec(uint64_t v, int width = 0) {   // right-aligned in `width` characters
    char b[24]; int n = 0;
    do { b[n++] = char('0' + v % 10); v /= 10; } while (v && n < 20);
    while (n < width && n < 24) b[n++] = ' ';
    while (n && size + 1 < cap) data[size++] = b[--n];
    data[size] = 0;
    return *this;
  }
  ReportText& end_line() { return add("\r\n"); }
};

// ---- the modules, by address range, kept as they load and unload ----
// LdrRegisterDllNotification tells the loading thread about each module (under the loader's lock),
// and the list made at the start holds the ones already there. A report reads it without a lock.
struct ModuleRange {
  volatile uintptr_t lo, hi;
  char name[64];
};
constexpr LONG kMaxModules = 1024;
static ModuleRange g_modules[kMaxModules];
static volatile LONG g_module_count = 0;
static volatile LONG g_module_lock = 0;   // the loader's callback and the first list: a few stores each
static void lock_modules() { while (InterlockedCompareExchange(&g_module_lock, 1, 0) != 0) YieldProcessor(); }
static void unlock_modules() { InterlockedExchange(&g_module_lock, 0); }
static void module_loaded(uintptr_t base, uintptr_t size, const wchar_t* name, size_t chars) {
  lock_modules();
  const LONG count = g_module_count;
  LONG i = 0;
  while (i < count && g_modules[i].lo != base) ++i;
  if (i < kMaxModules) {
    ModuleRange& m = g_modules[i];
    m.hi = m.lo;   // empty while the name is written
    size_t n = 0;
    for (; name && n < chars && n + 1 < sizeof m.name; ++n) m.name[n] = name[n] < 0x80 ? (char)name[n] : '?';
    m.name[n] = 0;
    m.lo = base;
    m.hi = base + size;
    if (i == count) InterlockedExchange(&g_module_count, count + 1);
  }
  unlock_modules();
}
static void module_unloaded(uintptr_t base) {
  lock_modules();
  for (LONG i = 0; i < g_module_count; ++i)
    if (g_modules[i].lo == base) g_modules[i].hi = base;
  unlock_modules();
}
// The module an address is in and the offset there. The game library is named from its own range
// (an AppContainer start maps it by hand, and the loader never hears of it).
static const char* module_at(uintptr_t address, uintptr_t* offset) {
  const uintptr_t game = (uintptr_t)host::game_image;
  if (game && address >= game && address < game + host::game_image_size) {
    *offset = address - game;
    return "melee_game.dll";
  }
  const LONG listed = g_module_count;
  const LONG count = listed < kMaxModules ? listed : kMaxModules;
  for (LONG i = 0; i < count; ++i) {
    const uintptr_t lo = g_modules[i].lo, hi = g_modules[i].hi;
    if (address >= lo && address < hi) {
      *offset = address - lo;
      return g_modules[i].name;
    }
  }
  *offset = address;
  return "?";
}
struct LdrName { USHORT length, maximum; const wchar_t* buffer; };
struct LdrDllData { ULONG flags; const LdrName* full_name; const LdrName* base_name; void* base; ULONG size; };
using LdrDllCallback = VOID(CALLBACK*)(ULONG reason, const LdrDllData* data, void* context);
using LdrRegisterDllNotificationFn = LONG(NTAPI*)(ULONG flags, LdrDllCallback callback, void* context, void** cookie);
static VOID CALLBACK on_module_change(ULONG reason, const LdrDllData* data, void*) {
  if (!data || !data->base) return;
  if (reason == 1)   // LDR_DLL_NOTIFICATION_REASON_LOADED
    module_loaded((uintptr_t)data->base, data->size, data->base_name ? data->base_name->buffer : nullptr,
                  data->base_name ? data->base_name->length / sizeof(wchar_t) : 0);
  else if (reason == 2)
    module_unloaded((uintptr_t)data->base);
}
static void list_modules() {
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  const auto subscribe = ntdll ? reinterpret_cast<LdrRegisterDllNotificationFn>(
                                     reinterpret_cast<void*>(GetProcAddress(ntdll, "LdrRegisterDllNotification")))
                               : nullptr;
  void* cookie = nullptr;
  if (subscribe) subscribe(0, on_module_change, nullptr, &cookie);   // first: a module loaded meanwhile is in one list or both
  static HMODULE modules[kMaxModules];
  DWORD bytes = 0;
  if (!K32EnumProcessModules(GetCurrentProcess(), modules, sizeof modules, &bytes)) return;
  for (DWORD i = 0; i < bytes / sizeof(HMODULE) && i < (DWORD)kMaxModules; ++i) {
    MODULEINFO info{};
    wchar_t name[MAX_PATH];
    if (!K32GetModuleInformation(GetCurrentProcess(), modules[i], &info, sizeof info)) continue;
    const DWORD chars = K32GetModuleBaseNameW(GetCurrentProcess(), modules[i], name, MAX_PATH);
    module_loaded((uintptr_t)info.lpBaseOfDll, info.SizeOfImage, name, chars);
  }
}

// ---- the files, opened without the heap ----
using NtCreateFileFn = LONG(NTAPI*)(HANDLE*, ACCESS_MASK, OBJECT_ATTRIBUTES*, IO_STATUS_BLOCK*, LARGE_INTEGER*, ULONG,
                                    ULONG, ULONG, ULONG, void*, ULONG);
static NtCreateFileFn g_nt_create_file = nullptr;
struct ReportPath { wchar_t text[1100]; USHORT bytes; };
static ReportPath g_text_path{}, g_dump_path{};
// The file in the working directory, as the system's own path (\??\C:\... or \??\UNC\server\...).
static void prepare_path(const wchar_t* file, ReportPath* out) {
  wchar_t full[1024];
  const DWORD n = GetFullPathNameW(file, 1024, full, nullptr);
  if (!n || n >= 1024) return;
  const wchar_t* rest = full;
  const wchar_t* prefix = L"\\??\\";
  if (full[0] == L'\\' && full[1] == L'\\') {
    if ((full[2] == L'?' || full[2] == L'.') && full[3] == L'\\') rest = full + 4;
    else { prefix = L"\\??\\UNC\\"; rest = full + 2; }
  }
  size_t k = 0;
  for (const wchar_t* p = prefix; *p; ++p) out->text[k++] = *p;
  for (const wchar_t* p = rest; *p && k + 1 < _countof(out->text); ++p) out->text[k++] = *p;
  out->text[k] = 0;
  out->bytes = (USHORT)(k * sizeof(wchar_t));
}
static HANDLE open_report_file(ReportPath& path) {
  if (!g_nt_create_file || !path.bytes) return INVALID_HANDLE_VALUE;
  UNICODE_STRING name{path.bytes, path.bytes, path.text};
  OBJECT_ATTRIBUTES attributes{sizeof attributes, nullptr, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr};
  IO_STATUS_BLOCK io{};
  HANDLE file = nullptr;
  constexpr ULONG kOverwriteIf = 5, kSynchronousIo = 0x20, kNotDirectory = 0x40;
  const LONG status = g_nt_create_file(&file, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &attributes, &io, nullptr,
                                       FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, kOverwriteIf, kSynchronousIo | kNotDirectory,
                                       nullptr, 0);
  return status >= 0 && file ? file : INVALID_HANDLE_VALUE;
}
static void write_out(HANDLE file, const char* data, size_t size) {
  while (file != INVALID_HANDLE_VALUE && size) {
    DWORD wrote = 0;
    if (!WriteFile(file, data, (DWORD)std::min<size_t>(size, 1u << 20), &wrote, nullptr) || !wrote) return;
    data += wrote;
    size -= wrote;
  }
}

// ---- what goes in the report ----
// What an unhandled C++ exception said. The thrown object and its type list are in the exception
// record (the Visual C++ layout for 64-bit programs: every pointer in the type list is an offset
// from the image base in parameter 3). Only an object that is a std::exception is read.
static void add_exception_text(const EXCEPTION_RECORD* er, ReportText& out) {
  if (er->ExceptionCode != 0xE06D7363u || er->NumberParameters < 4) return;
  __try {
    const uint8_t* base = (const uint8_t*)er->ExceptionInformation[3];
    const uint8_t* object = (const uint8_t*)er->ExceptionInformation[1];
    const int32_t* throw_info = (const int32_t*)er->ExceptionInformation[2];
    if (!base || !object || !throw_info) return;
    const int32_t* types = (const int32_t*)(base + throw_info[3]);
    const char* first = nullptr;
    for (int32_t i = 0; i < types[0] && i < 16; ++i) {
      const int32_t* type = (const int32_t*)(base + types[1 + i]);
      const char* name = (const char*)(base + type[1]) + 2 * sizeof(void*);
      if (i == 0) first = name;
      if (std::strcmp(name, ".?AVexception@std@@") != 0 || type[3] != -1) continue;
      const std::exception* e = (const std::exception*)(object + type[2]);
      out.add("exception text: ").add(first).add(": ").add(e->what()).end_line();
      return;
    }
    if (first) out.add("exception text: type ").add(first).end_line();
  } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// One step up a stopped thread's stack; false at its end or where it cannot be read.
static bool unwind_one(CONTEXT* c) {
  const DWORD64 rsp = c->Rsp;
  DWORD64 image = 0;
  PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(c->Rip, &image, nullptr);
  if (!function) {   // a leaf function: the return address is at the top of the stack
    __try { c->Rip = *(const DWORD64*)c->Rsp; c->Rsp += 8; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
  } else {
    void* handler_data = nullptr; DWORD64 establisher = 0;
    __try { RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c->Rip, function, c, &handler_data, &establisher, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
  }
  return c->Rip != 0 && c->Rsp > rsp;   // a stack only ever unwinds upwards
}
// Whether there is code at an address: memory that is committed and may be run.
static bool code_at(uintptr_t address) {
  MEMORY_BASIC_INFORMATION region{};
  if (!VirtualQuery((const void*)address, &region, sizeof region)) return false;
  constexpr DWORD kRun = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
  return region.State == MEM_COMMIT && (region.Protect & kRun) && !(region.Protect & (PAGE_GUARD | PAGE_NOACCESS));
}
// One word of the stopped thread's stack; false where it cannot be read.
static bool read_stack_word(DWORD64 address, DWORD64* out) {
  __try { *out = *(const DWORD64*)address; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
  return true;
}
// The call stack of the thread that stopped, as module+offset lines (no symbols are shipped). A deep
// one keeps its first 24 lines and its last 16: a stack overflow is the same few frames hundreds of
// times, and the last ones say where the recursion started.
// A call through a bad pointer stops where there is no code (null included: the walk from there had
// no line at all). It starts from the call's caller instead, as the Linux report does: the return
// address the call left on top of the stack, the stack pointer past it, as if the call had returned at
// once. When that word cannot be read, the walk starts at the fault as before.
static void add_stack(const CONTEXT* at, ReportText& out) {
  constexpr int kFirst = 24, kLast = 16, kMax = 16384;
  static char last[kLast][112];   // the reporter's own: one report per process
  CONTEXT c = *at;
  DWORD64 caller = 0;
  if (!code_at((uintptr_t)c.Rip) && read_stack_word(c.Rsp, &caller) && caller) {
    out.add("no code at the fault (a call through a bad pointer); the stack from its caller:").end_line();
    c.Rip = caller;
    c.Rsp += 8;
  }
  int frame = 0;
  for (bool more = c.Rip != 0; more && frame < kMax; ++frame) {
    uintptr_t offset = 0;
    const char* leaf = module_at((uintptr_t)c.Rip, &offset);
    char buffer[112];
    ReportText line{buffer, 0, sizeof buffer};
    line.add("stack ").dec((uint64_t)frame, 2).add(": ").add(leaf).add("+0x").hex(offset, 1);
    if (frame < kFirst) out.add(buffer).end_line();
    else std::memcpy(last[(frame - kFirst) % kLast], buffer, sizeof buffer);
    more = unwind_one(&c);
  }
  const int kept = frame - kFirst;
  if (kept > kLast) out.add("stack ...: ").dec((uint64_t)(kept - kLast)).add(" frames not shown").end_line();
  for (int i = std::max(0, kept - kLast); i < kept; ++i) out.add(last[i % kLast]).end_line();
}
// Where the last C++ exception was thrown. One that reaches the top of the program is reported with
// its text, but its call stack is gone by then: "No mapping for the Unicode character exists in the
// target multi-byte code page" did not say which file operation had failed. A vectored handler sees
// every throw first and keeps the return addresses; the report prints the last one. Ordinary caught
// exceptions pass through here too, so it only records (a few microseconds per throw).
static void* g_throw_stack[24];
static volatile LONG g_throw_depth = 0;
static volatile LONG g_throw_frozen = 0;
LONG WINAPI note_throw(EXCEPTION_POINTERS* info) {
  if (info->ExceptionRecord->ExceptionCode == 0xE06D7363u && !g_throw_frozen)
    InterlockedExchange(&g_throw_depth, (LONG)RtlCaptureStackBackTrace(0, 24, g_throw_stack, nullptr));
  return EXCEPTION_CONTINUE_SEARCH;
}
static void add_throw_stack(ReportText& out) {
  const LONG depth = g_throw_depth;
  for (LONG i = 0; i < depth && i < 24; ++i) {
    uintptr_t offset = 0;
    const char* leaf = module_at((uintptr_t)g_throw_stack[i], &offset);
    out.add("throw ").dec((uint64_t)i, 2).add(": ").add(leaf).add("+0x").hex(offset, 1).end_line();
  }
}
// The graphics drivers' own files (NVIDIA, AMD, Intel) and the Vulkan loader, by file name.
static bool graphics_driver_module(const char* name) {
  for (const char* driver : {"nvoglv64.dll", "nvwgf2umx.dll", "nvd3dumx.dll", "nvldumdx.dll", "amdvlk64.dll", "amdxx64.dll",
                             "amdxc64.dll", "atio6axx.dll", "atiumd6a.dll", "igvk64.dll", "igd10iumd64.dll", "igd12umd64.dll",
                             "igxelpicd64.dll", "vulkan-1.dll"})
    if (_stricmp(name, driver) == 0) return true;
  return false;
}

// ---- one report per process ----
// The first fault (or host::die) claims it, with its code. A later one on any thread, a fatal error
// included, never opens the files again: it waits a bounded time for the first report, then ends the
// process with the first one's code.
static volatile LONG64 g_claim = 0;               // 0, or 1 << 32 | the first one's exit code
static volatile DWORD g_writer_thread = 0;        // the thread writing it
static DWORD g_game_thread = 0;                   // the game runs on the thread that installed the handlers
// Manual-reset, one per step: the text, the replay (saved, or its limit reached), the minidump, the
// lines after it, the dialog.
static HANDLE g_text_done = nullptr, g_replay_done = nullptr, g_dump_done = nullptr, g_after_done = nullptr,
              g_report_done = nullptr;
// The replay's own limit. A 4 to 8 MB replay took players up to 8.5 s to save (source_host_replays.cpp),
// and the wait for an earlier match's save still going counts inside it.
constexpr DWORD kReplayLimit = 15000;
static DWORD first_code() { return (DWORD)g_claim; }
static void wait_for_report() {
  // The reporter ends the replay step itself at its limit; the margin here is only for that.
  constexpr DWORD kText = 10000, kReplay = kReplayLimit + 5000, kDump = 30000, kAfter = 5000, kDialog = 10 * 60 * 1000;
  if (!g_text_done || WaitForSingleObject(g_text_done, kText) != WAIT_OBJECT_0) return;
  if (WaitForSingleObject(g_replay_done, kReplay) != WAIT_OBJECT_0) return;
  if (WaitForSingleObject(g_dump_done, kDump) != WAIT_OBJECT_0) return;
  if (WaitForSingleObject(g_after_done, kAfter) != WAIT_OBJECT_0) return;
  WaitForSingleObject(g_report_done, kDialog);
}
static void claim_report(DWORD code) {
  if (InterlockedCompareExchange64(&g_claim, (LONG64)((1ull << 32) | code), 0) == 0) return;
  if (GetCurrentThreadId() != g_writer_thread) wait_for_report();
  TerminateProcess(GetCurrentProcess(), first_code());
}

// What the reporter writes: an exception, or host::die's message with the stack where it was called.
struct ReportJob {
  EXCEPTION_POINTERS* info;   // null for host::die
  const CONTEXT* context;     // where the stack starts
  DWORD thread;               // the thread that stopped
  const char* fatal;          // host::die's message, or null
};
static ReportJob g_job{};
static char g_report_buffer[64 << 10];
static ReportText g_report{g_report_buffer, 0, sizeof g_report_buffer};
static char g_head[640];   // the first line, for the dialog

// The text: the head line, the thread and the exception's text, the call stack, the guest trace.
// Each part is on disk before the next is put together.
static void write_text() {
  ReportText head{g_head, 0, sizeof g_head};
  if (g_job.info) {
    const EXCEPTION_RECORD* er = g_job.info->ExceptionRecord;
    uintptr_t offset = 0;
    const char* leaf = module_at((uintptr_t)er->ExceptionAddress, &offset);
    head.add("CRASH: exception ").hex(er->ExceptionCode, 8).add(" at ").hex((uintptr_t)er->ExceptionAddress, 16)
        .add(" (").add(leaf).add("+0x").hex(offset, 1).add("), version " MELEE_PORT_VERSION);
  } else {
    head.add("FATAL: ").add(g_job.fatal).add(", version " MELEE_PORT_VERSION);
  }
  g_report.add(g_head).end_line();
  if (g_job.info) {
    g_report.add("thread ").dec(g_job.thread)
        .add(g_job.thread == g_game_thread ? " (the game's own thread)" : " (not the game's thread)").end_line();
    add_exception_text(g_job.info->ExceptionRecord, g_report);
  } else if (g_job.fatal && std::strstr(g_job.fatal, "internal error")) {
    add_throw_stack(g_report);   // an internal error is an exception that reached the top: where it was thrown
  }
  const HANDLE file = open_report_file(g_text_path);
  size_t written = 0;
  write_out(file, g_report.data, g_report.size);
  written = g_report.size;
  if (g_job.context) add_stack(g_job.context, g_report);
  write_out(file, g_report.data + written, g_report.size - written);
  written = g_report.size;
  write_out(file, g_report.data + written, g_report.size - written);
  if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
}
static void write_dump() {
  const HANDLE file = open_report_file(g_dump_path);
  if (file == INVALID_HANDLE_VALUE) return;
  MINIDUMP_EXCEPTION_INFORMATION exception{g_job.thread, g_job.info, FALSE};
  MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal, g_job.info ? &exception : nullptr,
                    nullptr, nullptr);
  CloseHandle(file);
}
// The replay, on a thread of its own (waiting from the start) so that the reporter can stop waiting
// for it: saving takes the heap and the disk, and the thread that crashed may hold the heap's lock.
// Past its limit the minidump is written anyway, and a save still going may land while it is.
static HANDLE g_replay_wake = nullptr, g_replay_saved = nullptr;
static volatile LONG g_replay_late = 0;
static void save_replay() {
  __try { g_game_hooks.replay(g_job.info); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static DWORD WINAPI replay_main(void*) {
  WaitForSingleObject(g_replay_wake, INFINITE);
  save_replay();
  SetEvent(g_replay_saved);
  return 0;
}
static void replay_step() {
  if (!g_job.info || !g_game_hooks.replay) return;   // host::die's report has no exception to ask about
  if (!g_replay_wake) {   // no thread for it: here, without a limit
    save_replay();
    return;
  }
  SetEvent(g_replay_wake);
  if (WaitForSingleObject(g_replay_saved, kReplayLimit) != WAIT_OBJECT_0) InterlockedExchange(&g_replay_late, 1);
}
// After the files: the report's lines in the log (up to the guest trace; host::die wrote its own
// FATAL line), the game's notes, and the log written out.
static void after_report() {
  char line[512];
  bool first = true;
  for (size_t at = 0; at < g_report.size;) {
    size_t end = at;
    while (end < g_report.size && g_report.data[end] != '\r' && g_report.data[end] != '\n') ++end;
    const size_t n = std::min(end - at, sizeof line - 1);
    std::memcpy(line, g_report.data + at, n);
    line[n] = 0;
    if (std::strncmp(line, "last guest function", 19) == 0) break;
    if (n && !(first && !g_job.info)) host::log("%s", line);
    first = false;
    at = end;
    while (at < g_report.size && (g_report.data[at] == '\r' || g_report.data[at] == '\n')) ++at;
  }
  if (g_replay_late) {
    const char* named = nullptr;
    unsigned closing = 0;
    if (g_game_hooks.replay_closing && g_game_hooks.replay_closing(&named, &closing))
      host::log("crash report: the match's replay is saved (%s); closing its file had taken %u s, and the minidump "
                "did not wait for the close", named, closing);
    else
      host::log("crash report: the match's replay was not saved within %lu s; the minidump did not wait for it",
                kReplayLimit / 1000);
  }
  if (g_job.info && g_game_hooks.notes) g_game_hooks.notes(g_job.info);
  host::log_flush();
}
static void report_dialog() {
  if (!g_crash_dialog) return;
  // A crash on a helper thread leaves the match running behind this message, so it says when the
  // game closes: a player in an online match pressed OK mid-game expecting to play on.
  static char text[1024];
  ReportText t{text, 0, sizeof text};
  t.add(g_head).add("\n\n").add(PRODUCT_NAME).add(g_job.info ? " crashed" : " stopped with an error")
      .add(" and closes when you press OK. melee_port_crash.txt, melee_port_crash.dmp and melee_port.log in the game "
           "folder describe what happened.");
  MessageBoxA(nullptr, text, product::kName, MB_ICONERROR | MB_OK);
}
// Each step on its own: a fault in one (a stack it cannot read, a dump that fails) does not stop the
// next. The text first, then the replay (within its limit), then the minidump, then the rest.
static void report_job() {
  __try { write_text(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
  SetEvent(g_text_done);
  host::mark_dying();   // a crashing process: from here a wait for a file still being written is short
  replay_step();
  SetEvent(g_replay_done);
  __try { write_dump(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
  SetEvent(g_dump_done);
  __try { after_report(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
  SetEvent(g_after_done);
  __try { report_dialog(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
  SetEvent(g_report_done);
}

// The reporter thread, waiting from the start. A thread out of stack has a few kilobytes left (the
// game's own keeps 64 KB back): too little for a report, so the thread that stopped only hands its
// exception over and waits. A game that ran out of stack used to close with 0xC0000005 and an empty
// melee_port_crash.txt or none (Unlocked issue 28). It does nothing else, so nothing can keep it
// from starting the text (the filter watch below has a thread of its own).
static HANDLE g_reporter_wake = nullptr;
static DWORD g_reporter_id = 0;
static void run_report() {
  if (g_reporter_wake && GetCurrentThreadId() != g_reporter_id) {
    g_writer_thread = g_reporter_id;
    SetEvent(g_reporter_wake);
    wait_for_report();
  } else {   // no reporter thread, or the fault is its own: written here
    g_writer_thread = GetCurrentThreadId();
    report_job();
  }
}

LONG WINAPI crash_filter(EXCEPTION_POINTERS* info) {
  ::gx::cache_store::freeze();   // first: no cache save starts or lands from a crashing process
  const DWORD code = info->ExceptionRecord->ExceptionCode;
  // Quitting already, and the fault is in a graphics driver tearing down: everything is saved, so
  // end quietly instead of offering a crash report for it. A crash being reported already is waited
  // for, as any later fault does, and the process ends with its code.
  if (host::process_ending()) {
    uintptr_t offset = 0;
    const char* leaf = module_at((uintptr_t)info->ExceptionRecord->ExceptionAddress, &offset);
    if (graphics_driver_module(leaf)) {
      claim_report(0);   // returns when no report is in progress
      host::log("exit: %s faulted while the game was closing (exception %08lX); ended quietly", leaf, code);
      host::log_flush();
      TerminateProcess(GetCurrentProcess(), 0);
    }
  }
  claim_report(code);   // returns for the first fault only
  g_job = ReportJob{info, info->ContextRecord, GetCurrentThreadId(), nullptr};
  run_report();
  TerminateProcess(GetCurrentProcess(), code);
  return EXCEPTION_EXECUTE_HANDLER;
}

// Which unhandled-exception filter is installed, once a second from a thread of its own. It is set
// once at the start and never taken back: an overlay, a capture tool or a driver may install its own,
// and taking it back would leave that one without its own crash handling. A crash then leaves no
// report from the game, so the log says when the filter changes hands and to which module (the line
// that would have said, for issue 28, that an overlay had taken it). Reading it means setting it, so
// ours is in place for the instant between two calls and the other one is put straight back; one set
// by someone in that instant stays. The line takes the log's lock, which a thread that crashed may
// hold, so it is never written from the reporter's thread; it stops once a crash is being reported.
static LPTOP_LEVEL_EXCEPTION_FILTER g_filter_owner = nullptr;
static volatile LONG g_filter_changes = 0;
static void watch_filter() {
  LPTOP_LEVEL_EXCEPTION_FILTER now = SetUnhandledExceptionFilter(crash_filter);
  if (now != crash_filter) {
    const LPTOP_LEVEL_EXCEPTION_FILTER between = SetUnhandledExceptionFilter(now);
    if (between != crash_filter) {
      SetUnhandledExceptionFilter(between);
      now = between;
    }
  }
  if (now == g_filter_owner) return;
  g_filter_owner = now;
  if (now == crash_filter) {
    host::log("crash report: the unhandled-exception filter is the game's again");
  } else {
    uintptr_t offset = 0;
    const char* leaf = now ? module_at((uintptr_t)now, &offset) : "nothing";
    host::log("crash report: the unhandled-exception filter is now %s+0x%llX, not the game's: a crash leaves no report "
              "from the game while it stays", leaf, (unsigned long long)offset);
  }
  InterlockedIncrement(&g_filter_changes);
}
static DWORD WINAPI reporter_main(void*) {
  for (;;)
    if (WaitForSingleObject(g_reporter_wake, INFINITE) == WAIT_OBJECT_0) report_job();
}
static DWORD WINAPI watcher_main(void*) {
  for (;;) {
    Sleep(1000);
    if (!g_claim) watch_filter();
  }
}

// host::die (a guest fault, including one in a mod's own code, or any other fatal error) exits
// without an exception, so it writes the same report here: melee_port_crash.txt with the host's own
// call stack (a guest fault is raised by the host function that read the bad address, and the guest
// trace alone does not say which one), a minidump of the process, and the dialog that names those
// files. After a crash it writes nothing and ends the process with that crash's code.
void die_report(const char* message) {
  claim_report((DWORD)host::kDieExit);
  test_die_report_open();   // the die-crash test kind: a crash on another thread now
  static char fatal[600];
  ReportText text{fatal, 0, sizeof fatal};
  text.add(message);
  CONTEXT here{};
  here.ContextFlags = CONTEXT_FULL;
  RtlCaptureContext(&here);
  g_job = ReportJob{nullptr, &here, GetCurrentThreadId(), fatal};
  run_report();
}

#else
#include "full/crash_linux.inl"
#endif

// The test crashes below. A frame of 2 KB per call overflows any thread's stack in a few hundred calls.
#ifdef _MSC_VER
#define CRASH_TEST_NOINLINE __declspec(noinline)
#else
#define CRASH_TEST_NOINLINE __attribute__((noinline))
#endif
static volatile int g_test_recurse = 1;
static CRASH_TEST_NOINLINE int test_stack_overflow(volatile char* above) {
  volatile char frame[2048];
  frame[0] = above ? (char)(above[0] + 1) : 0;
  frame[sizeof frame - 1] = frame[0];
  return g_test_recurse ? test_stack_overflow(frame) + frame[sizeof frame - 1] : 0;
}
static void test_overflow() { test_stack_overflow(nullptr); }
static CRASH_TEST_NOINLINE void test_access_violation() {
  volatile int* volatile target = nullptr;
  *target = 1;
}
static void test_game_read() { g_game_hooks.game_read(nullptr); }
#ifdef _WIN32
// A library that takes the unhandled-exception filter and lets the crash go on to Windows, as an
// overlay or a driver may.
static LONG WINAPI test_stand_in_filter(EXCEPTION_POINTERS*) { return EXCEPTION_CONTINUE_SEARCH; }
// A guard page that the game library's own code touches, handled further up as the code that set the
// guard would: nothing may end the game for it.
static void test_guard_page() {
  void* page = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
  bool handled = false;
  if (page) {
    __try {
      g_game_hooks.game_read((const volatile int*)page);
    } __except (GetExceptionCode() == STATUS_GUARD_PAGE_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
      handled = true;
    }
    VirtualFree(page, 0, MEM_RELEASE);
  }
  host::log(handled ? "test: a guard page exception inside the game library was handled; the game carries on"
                    : "test: the guard page was not reached");
}
#endif
#if defined(__linux__) && defined(__x86_64__)
// walk-fault: on the game's thread, a call through a null pointer from a stack damaged further up. The
// return address on top is the game's own code (the first instruction of mu_test_read), and the one
// above it points at no code, where the unwinder faults as it reads the code there. The words around
// are readable (the game's crash notes read 512 of them).
static uintptr_t g_test_damaged_stack[2048];
[[noreturn]] static void test_walk_fault() {
  uintptr_t* const top = &g_test_damaged_stack[1024];
  top[0] = reinterpret_cast<uintptr_t>(g_game_hooks.game_read);
  top[1] = 0x10;
  asm volatile("mov %0, %%rsp\n\txor %%eax, %%eax\n\tjmp *%%rax" : : "r"(top) : "rax", "memory");
  __builtin_unreachable();
}
#endif

// MELEE_TEST_CRASH=<frame>: a deliberate crash during that frame, for the crash report gates. Only a
// hidden or headless run arms it (players never start one). It is an ordinary fault, so
// melee_port_crash.txt, the minidump and the log line come from the crash handlers exactly as for a
// real crash. In a --fast run it can land a frame or two late, and the log line names the frame it hit.
// MELEE_TEST_CRASH_KIND picks the fault and its thread:
//   (none)           an access violation on a thread of its own
//   throw            an unhandled C++ exception there, for the report's text line
//   worker-overflow  a stack overflow there
//   game             an access violation on the game's own thread, in the host, inside a game call
//   overflow         a stack overflow on the game's own thread, inside a game call
//   game-call        the game calls the host through a bad pointer: the fault is the game's own
//   game-call-null   the same through a null pointer
//   game-code        an instruction in the game library itself faults, on the game's own thread
//   replaced         a library takes the unhandled-exception filter and keeps it, then an access
//                    violation on a thread of its own: no report from the game, and the log names it
//   guard-page       not a crash: a guard page exception in the game library's code, handled further
//                    up; the game carries on
//   die-crash        a fatal error (host::die) on a thread of its own, and while its report is being
//                    written an access violation on another thread: the fatal error owns the report
//                    and the exit (70)
//   walk-fault       Linux: game-call-null from a stack damaged further up, so the walk from the
//                    caller faults; the report goes on
void arm_test_crash(bool automated) {
  const char* text = host::test_env::getenv("MELEE_TEST_CRASH");
  if (!text || !*text) return;
  char* end = nullptr;
  const unsigned long frame = std::strtoul(text, &end, 10);
  if (!automated || !end || *end || frame == 0) {
    host::log("test: MELEE_TEST_CRASH ignored (%s)", automated ? "not a frame number" : "hidden runs only");
    return;
  }
  const char* kind_text = host::test_env::getenv("MELEE_TEST_CRASH_KIND");
  const std::string kind = kind_text ? kind_text : "";
  bool known = kind.empty();
  for (const char* k : {"throw", "worker-overflow", "game", "overflow", "game-call", "game-call-null", "game-code", "replaced",
                        "guard-page", "die-crash", "walk-fault"})
    known = known || kind == k;
  if (!known) {
    host::log("test: MELEE_TEST_CRASH_KIND %s ignored (not a kind)", kind.c_str());
    return;
  }
  host::log("test: crash armed for frame %lu%s%s", frame, kind.empty() ? "" : ", kind ", kind.c_str());
  std::thread([frame, kind] {
    // Profiler frames or retraces, whichever moves. The armed line is written again once the game runs.
    const auto now = [] { return std::max(host::profiler_frame_id(), host::retrace_count()); };
    while (now() < 1) Sleep(1);
    host::log("test: crash armed for frame %lu", frame);
    while (now() < frame) Sleep(1);
    host::log(kind == "guard-page" ? "test: guard page at frame %u" : "test: forced crash at frame %u", now());
    if (kind == "throw") throw std::runtime_error("test exception text");
    if (kind == "worker-overflow") { test_overflow(); return; }
    if (kind == "die-crash") {
      g_test_die_report_open = [] {
        std::thread(test_access_violation).detach();
        Sleep(2000);   // the access violation reaches the crash handlers meanwhile
      };
      host::die("test: a fatal error, then a crash on another thread while its report is written");
    }
    if (kind == "game-call" || kind == "game-call-null") {
      if (g_game_hooks.break_call) g_game_hooks.break_call(kind == "game-call" ? 0x10 : 0);
      else host::log("test: game-call has no game library to break in this build");
      return;
    }
    void (*in_game)() = kind == "game" ? test_access_violation : kind == "overflow" ? test_overflow
                      : kind == "game-code" ? test_game_read : nullptr;
#ifdef _WIN32
    if (kind == "guard-page") in_game = test_guard_page;
#endif
#if defined(__linux__) && defined(__x86_64__)
    if (kind == "walk-fault") in_game = test_walk_fault;
#endif
    if (in_game) {
      const bool reads = kind == "game-code" || kind == "guard-page" || kind == "walk-fault";
      if (!g_game_hooks.run_in_call || (reads && !g_game_hooks.game_read))
        host::log("test: %s needs the game library's test hooks, which this build does not have", kind.c_str());
      else
        g_game_hooks.run_in_call(in_game);
      return;
    }
    if (kind == "guard-page") { host::log("test: guard-page is a Windows kind"); return; }
    if (kind == "walk-fault") { host::log("test: walk-fault is a Linux kind"); return; }
#ifdef _WIN32
    if (kind == "replaced") {
      // Then wait until the filter watch has seen it (once a second), so the log names it.
      const LONG seen = g_filter_changes;
      host::log("test: a stand-in takes the unhandled-exception filter at frame %u", now());
      SetUnhandledExceptionFilter(test_stand_in_filter);
      for (int i = 0; i < 5000 && g_filter_changes == seen; ++i) Sleep(1);
    }
#endif
    test_access_violation();
  }).detach();
}

#ifdef _WIN32
// The crash handlers, installed from the thread the game then runs on (app/main.cpp).
void crash_install() {
  g_game_thread = GetCurrentThreadId();
  // Room for the filter on the game's own thread when it runs out of stack (64 KB of its 1 MB; the
  // game uses at most about 128 KB, host_stack.cpp).
  ULONG guarantee = 64u << 10;
  if (!SetThreadStackGuarantee(&guarantee))
    host::log("crash report: the game's thread keeps no stack back for a stack overflow (error %lu)", GetLastError());
  if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
    g_nt_create_file = reinterpret_cast<NtCreateFileFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtCreateFile")));
  prepare_path(L"melee_port_crash.txt", &g_text_path);
  prepare_path(L"melee_port_crash.dmp", &g_dump_path);
  list_modules();
  g_text_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  g_replay_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  g_dump_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  g_after_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  g_report_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  g_filter_owner = crash_filter;
  SetUnhandledExceptionFilter(crash_filter);
  AddVectoredExceptionHandler(1, note_throw);
  const bool events = g_text_done && g_replay_done && g_dump_done && g_after_done && g_report_done;
  // The replay's thread first, then the reporter's (each waits on its event, set before it starts).
  HANDLE replay_wake = events ? CreateEventW(nullptr, FALSE, FALSE, nullptr) : nullptr;
  g_replay_saved = replay_wake ? CreateEventW(nullptr, TRUE, FALSE, nullptr) : nullptr;
  g_replay_wake = g_replay_saved ? replay_wake : nullptr;
  const HANDLE replay = g_replay_wake ? CreateThread(nullptr, 1u << 20, replay_main, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION,
                                                     nullptr)
                                      : nullptr;
  if (replay) {
    CloseHandle(replay);
  } else {
    g_replay_wake = nullptr;   // the reporter saves it, without a time limit
    host::log("crash report: no replay thread (error %lu); a crashed match's replay is saved without a time limit",
              GetLastError());
  }
  HANDLE wake = events ? CreateEventW(nullptr, FALSE, FALSE, nullptr) : nullptr;
  g_reporter_wake = wake;
  const HANDLE reporter = wake ? CreateThread(nullptr, 1u << 20, reporter_main, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION,
                                              &g_reporter_id)
                               : nullptr;
  if (reporter) {
    CloseHandle(reporter);
  } else {
    g_reporter_wake = nullptr;   // a report is written on the thread that stopped
    host::log("crash report: no reporter thread (error %lu); a stack overflow may leave no report", GetLastError());
  }
  // Last: it looks at the filter a second from now, and once a second after that.
  const HANDLE watcher = CreateThread(nullptr, 256u << 10, watcher_main, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
  if (watcher) CloseHandle(watcher);
  else host::log("crash report: no thread to watch the unhandled-exception filter (error %lu)", GetLastError());
}
#endif


// A C++ exception that nothing handles (a file name the system cannot convert, a damaged file a
// parser gives up on) used to end the game with a bare exception code. It is reported with its own
// text instead, so the crash report says what failed.
[[noreturn]] void report_unhandled() {
  ::gx::cache_store::freeze();   // first: no cache save starts or lands from a failing process
  // An exception during shutdown follows the usual process-ending path.
  if (host::process_ending()) {
#ifdef _WIN32
    claim_report(0);   // returns when no report is in progress
#elif !defined(__APPLE__)
    linux_claim_report(0);   // the same: returns when no report is in progress (or this thread's own abort note)
#endif
    TerminateProcess(GetCurrentProcess(), 0);
  }
  InterlockedExchange(&g_throw_frozen, 1);   // the rethrow below is not where it came from
  try {
    if (std::exception_ptr error = std::current_exception()) std::rethrow_exception(error);
  } catch (const std::exception& error) {
    host::die("the game stopped on an internal error: %s", error.what());
  } catch (...) {
    host::die("the game stopped on an internal error of an unknown kind");
  }
  host::die("the game stopped itself (abort)");
}
// Setters for the file-statics above, written from melee_main.
void crash_set_dialog(bool on) { g_crash_dialog = on; }
