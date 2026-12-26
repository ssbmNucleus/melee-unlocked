// What runs before the C runtime and before main: the AVX2 check, --print-info and the arguments
// read ahead of the C++ initializers. The initializer (mu_early_guard in .CRT$XCC) lives here and
// is kept by the linker's /include. Moved out of main.cpp unchanged (see early_start.h).
// SPDX-License-Identifier: GPL-2.0-or-later
#define NOMINMAX
#include "early_start.h"
#include "crash_report.h"
#include <windows.h>
#include <shellapi.h>   // CommandLineToArgvW: the options read before the C++ initialisers run
#ifdef _MSC_VER
#include <intrin.h>
#endif
#include "cli_flags.h"
#include "host_exit.h"
#include "ppc.h"
#include "product_identity.h"
#include "public_build.h"   // --print-info: public_build
#include "test_env.h"
#include "user_data.h"
#ifdef _WIN32
#include "plugin_gate.h"   // fighter plugin approval: --print-info
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#if defined(__linux__) || defined(__APPLE__)
#include <algorithm>
#include <fstream>
#include "../mac/elf_types.h"
#endif
#ifdef __APPLE__
#include "../mac/platform_paths.h"
#endif
#ifndef MELEE_PORT_VERSION
#define MELEE_PORT_VERSION "dev"
#endif


// The runtime and the game library are built for AVX2. Without it the first AVX2 instruction
// kills the process before anything is logged, so say so plainly instead (this file is not AVX2).
#ifdef __APPLE__
#include "../mac/cpu_check.h"
#endif
#ifndef MELEE_CPU_BASELINE_NAME
#define MELEE_CPU_BASELINE_NAME "AVX2"
#endif
bool cpu_has_avx2() {
#ifdef __APPLE__
  return mac_host::cpu_ok();
#else
  int r[4];
  __cpuid(r, 0); if (r[0] < 7) return false;
  __cpuid(r, 1); const bool osxsave = (r[2] >> 27) & 1, avx = (r[2] >> 28) & 1;
  if (!osxsave || !avx || (_xgetbv(0) & 6) != 6) return false;
  __cpuidex(r, 7, 0); return (r[1] >> 5) & 1;
#endif
}

// ...and the check in melee_main is too late to catch it. The runtime and guest libraries are built
// for AVX2, and their C++ static initialisers run before main does, so a CPU without AVX2 died
// during CRT startup: exit code 0xC000001D, no log file written, and the message below never shown.
// A player reported exactly that, and the empty folder they were asked to find the log in is what
// gave it away.
//
// The initialiser slots run in this order: XCC (compiler), XCL (library), XCU (user). Every static
// constructor in the runtime and guest libraries is XCU, so XCC is ahead of all of them and is
// still after the C runtime has set itself up.
//
// The first attempt used .CRT$XIB, which is a slot the CRT uses for its own early initialisation,
// and it ran before the CRT was ready. That is a plausible way to get a wrong answer out of a
// check that is correct everywhere else, which is why the message below prints what the processor
// actually reported rather than only the conclusion.
// --print-info: one JSON object about this build on stdout, then exit 0, for a launcher or a script
// that wants to know what an executable is without starting it: no disc, no window, no message box,
// no log file. On Windows it runs from the initialiser slot below, ahead of the AVX2 refusal and of
// every static constructor, so it also answers on a processor that cannot run the game (that is
// what cpu_supported says). For the same reason it uses Win32 calls and plain character handling,
// nothing that needs the C++ runtime's initialisers. Fields:
//   version, product (product_identity.h kToken: "Nucleus", not the display name), upstream (the project it
//   is built from, "Melee Unlocked"), engine (always "source"), cpu_baseline, cpu_supported,
//   game_library (the Source Port's library beside the program, else null), plugin_format and
//   plugin_abi (what a .mufighter plugin must be built for, read from that library without running
//   any of it; null when it cannot be read), linked_fighters (m-ex fighters linked into the library
//   rather than shipped as plugins, a list; null when unknown), game_library_error (why those three
//   are null: the library missing, cut short, damaged, or its fields not of their shape, a 32-digit hex
//   ABI id and fighter folder names; null when they were read, or when this platform has no library),
//   fighters_folder (the default folder of installed fighters and plugins: "fighters" beside the
//   program; null when that path is not UTF-8), and the options this build
//   takes, each true or false: fighters_dir, no_crash_dialog, no_dialogs, replay_speed, replay_start,
//   replay_end, record_video; public_build
//   (built with NUCLEUS_PUBLIC_BUILD, public_build.h) and game_public_build (the library beside it was
//   too: it exports mu_public_build; null when it cannot be read). windows-build/client_release.py
//   packages only a build where both are true. If reading any of it fails, the answer is {"error": "..."} and exit code 1, still
//   without a window (answer()). The Source Port adds fighter plugin approval (plugin_gate.h):
//   plugin_signing_keys (signing keys built in), plugin_test_key (true only in a test build),
//   plugin_approvals (the approvals file), plugins_folder (null: none) and plugins_blocked (the plugins
//   a run would leave out: file, name, sha256, signature, approval "none" or "refused").
namespace print_info {
struct Text {
  char data[32768];   // room for the plugin fields (plugin_gate.h print_info_fields)
  size_t size;
  void add(const char* s) { while (*s && size + 1 < sizeof data) data[size++] = *s++; data[size] = 0; }
  void add_char(char c) { const char s[2] = {c, 0}; add(s); }
  // A JSON string, or null. Always valid JSON: a byte that does not start a whole UTF-8 character is
  // written as U+FFFD (the fields that must be exact are checked before they get here).
  void add_string(const char* s) {
    if (!s) { add("null"); return; }
    static const char hex[] = "0123456789abcdef";
    add_char('"');
    while (*s) {
      const unsigned char c = (unsigned char)*s;
      if (c == '"' || c == '\\') { add_char('\\'); add_char((char)c); ++s; }
      else if (c < 0x20 || c == 0x7f) { add("\\u00"); add_char(hex[c >> 4]); add_char(hex[c & 15]); ++s; }
      else if (const size_t n = utf8_length(s)) { for (size_t i = 0; i < n; ++i) add_char(s[i]); s += n; }
      else { add("\\ufffd"); ++s; }
    }
    add_char('"');
  }
  // The length of the UTF-8 character at s (1 to 4), or 0 when it is not one (a stray or overlong byte,
  // a surrogate, past U+10FFFF, cut short).
  static size_t utf8_length(const char* text) {
    const unsigned char* s = (const unsigned char*)text;
    const unsigned char c = s[0];
    const auto tail = [&](int i) { return s[i] >= 0x80 && s[i] <= 0xbf; };
    if (c < 0x80) return 1;
    if (c >= 0xc2 && c <= 0xdf) return tail(1) ? 2 : 0;
    if (c >= 0xe0 && c <= 0xef) {
      const unsigned char low = c == 0xe0 ? 0xa0 : 0x80, high = c == 0xed ? 0x9f : 0xbf;
      return s[1] >= low && s[1] <= high && tail(2) ? 3 : 0;
    }
    if (c >= 0xf0 && c <= 0xf4) {
      const unsigned char low = c == 0xf0 ? 0x90 : 0x80, high = c == 0xf4 ? 0x8f : 0xbf;
      return s[1] >= low && s[1] <= high && tail(2) && tail(3) ? 4 : 0;
    }
    return 0;
  }
  static bool valid_utf8(const char* s) {
    for (size_t n; *s; s += n) if (!(n = utf8_length(s))) return false;
    return true;
  }
  void add_uint(unsigned v) { char b[12]; int n = 0; do { b[n++] = char('0' + v % 10); v /= 10; } while (v); while (n) add_char(b[--n]); }
  void field(const char* name) { add(size > 1 ? ",\"" : "\""); add(name); add("\":"); }
};
// mu_fighter_plugin_info in the game library (sourceport/game/mexft/mexft_plugins.c), the same layout.
struct FighterPluginInfo { unsigned int size, format; char abi[36]; char linked[512]; };

// What was read is a file's bytes, so it is printed only in the shape the library writes it: the ABI
// id as 32 lowercase hex digits (tools/mexft/mexft_abi.py) ended in its field, the linked fighters as
// m-ex folder names (letters, digits, _ and -) separated by commas and ended in theirs. Null when it
// fits, else why not.
static const char* info_problem(const FighterPluginInfo& info) {
  if (info.format == 0) return "its fighter plugin information is damaged (no format)";
  for (int i = 0; i < 32; ++i) {
    const char c = info.abi[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
      return "its fighter plugin ABI id is damaged (not 32 hexadecimal digits)";
  }
  if (info.abi[32] != 0) return "its fighter plugin ABI id is damaged (not 32 hexadecimal digits)";
  size_t at = 0, name = 0;
  for (; at < sizeof info.linked && info.linked[at]; ++at) {
    const char c = info.linked[at];
    if (c == ',') {
      if (!name) return "its list of linked fighters is damaged (an empty name)";
      name = 0;
    } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
      if (++name > 120) return "its list of linked fighters is damaged (a name too long)";
    } else {
      return "its list of linked fighters is damaged (not fighter folder names)";
    }
  }
  if (at == sizeof info.linked) return "its list of linked fighters is damaged (not ended)";
  if (at && !name) return "its list of linked fighters is damaged (an empty name)";
  return nullptr;
}

#ifdef _WIN32
static void utf8(const wchar_t* in, char* out, int size) {
  if (!WideCharToMultiByte(CP_UTF8, 0, in, -1, out, size, nullptr, nullptr)) out[0] = 0;
}
// The library mapped without running any of it (no DllMain, no imports resolved), so only its data
// is read: the export is a plain struct with no pointers in it, read only if it lies inside the image.
// *public_game: 1 when the library was built with NUCLEUS_PUBLIC_BUILD (it exports mu_public_build,
// sourceport/game/shim/mu_entry.c), 0 when it maps without that export, left alone when it does not map.
// Null when it was read, else why not.
static const char* plugin_info(const wchar_t* library, FighterPluginInfo* out, int* public_game) {
  if (host::test_env::agent_copy()) host::user_data::require_agent_path(library, "the game library");
  if (GetFileAttributesW(library) == INVALID_FILE_ATTRIBUTES) return "not found beside the program";
  const HMODULE lib = LoadLibraryExW(library, nullptr, DONT_RESOLVE_DLL_REFERENCES);
  if (!lib) return "it cannot be opened as a library: cut short, damaged or not a Windows library";
  *public_game = GetProcAddress(lib, "mu_public_build") ? 1 : 0;
  const auto* base = reinterpret_cast<const unsigned char*>(lib);
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  const size_t image = nt->OptionalHeader.SizeOfImage;
  const auto* info = reinterpret_cast<const unsigned char*>(GetProcAddress(lib, "mu_fighter_plugin_info"));
  const char* problem = nullptr;
  if (!info) problem = "no fighter plugin information (mu_fighter_plugin_info) in it";
  else if (info < base || (size_t)(info - base) > image || image - (size_t)(info - base) < sizeof *out)
    problem = "its fighter plugin information lies outside it (damaged)";
  else if (reinterpret_cast<const FighterPluginInfo*>(info)->size < sizeof *out)
    problem = "its fighter plugin information is cut short or from another version";
  else
    *out = *reinterpret_cast<const FighterPluginInfo*>(info);
  FreeLibrary(lib);
  return problem;
}
// A program built for the Windows subsystem: stdout is whatever the caller handed over (a pipe, a
// file), else the console it was started from.
void write_out(const char* data, size_t size) {
  HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  if (!out || out == INVALID_HANDLE_VALUE || GetFileType(out) == FILE_TYPE_UNKNOWN) {
    AttachConsole(ATTACH_PARENT_PROCESS);   // fails when there is none, or when attached already
    out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  }
  if (out == INVALID_HANDLE_VALUE) return;
  DWORD written = 0;
  WriteFile(out, data, (DWORD)size, &written, nullptr);   // no FlushFileBuffers: on a pipe it waits for the reader
}
#elif defined(__linux__) || defined(__APPLE__)
// Read the ELF's exported data without loading code or resolving any dependencies. Null when it was
// read, else why not.
static const char* plugin_info(const std::filesystem::path& library, FighterPluginInfo* out, int* public_game) {
  std::ifstream file(library, std::ios::binary | std::ios::ate);
  if (!file) return "not found beside the program";
  const auto end = file.tellg();
  if (end < 0) return "it cannot be read";
  const uint64_t size = end;
  const auto fits = [](uint64_t offset, uint64_t length, uint64_t total) {
    return offset <= total && length <= total - offset;
  };
  const auto read = [&](uint64_t offset, void* result, size_t length) {
    return fits(offset, length, size) && file.seekg(offset) &&
           file.read(static_cast<char*>(result), length);
  };
  mac_elf::Ehdr header{};
  if (!read(0, &header, sizeof header)) return "it is cut short (not even an ELF header)";
#ifdef MU_NATIVE_MAC_ARM64
  constexpr uint16_t machine = 183;   // EM_AARCH64
#else
  constexpr uint16_t machine = 62;    // EM_X86_64
#endif
  constexpr uint32_t program_bits = 1, string_table = 3, dynamic_symbols = 11;
  if (std::memcmp(header.ident, "\177ELF\2\1\1", 7) || header.type != 3 ||
      header.machine != machine || header.shentsize != sizeof(mac_elf::Shdr))
    return "it is not an ELF library for this CPU";
  if (!fits(header.shoff, uint64_t(header.shnum) * sizeof(mac_elf::Shdr), size))
    return "it is cut short or damaged (its section table is past its end)";
  const auto section = [&](unsigned index, mac_elf::Shdr& value) {
    return index < header.shnum && read(header.shoff + index * sizeof value, &value, sizeof value);
  };
  mac_elf::Shdr symbols{}, names{};
  for (unsigned i = 0; section(i, symbols); ++i) {
    if (symbols.type != dynamic_symbols) continue;
    if (!section(symbols.link, names) || names.type != string_table ||
        symbols.entry_size != sizeof(mac_elf::Sym) || !fits(symbols.offset, symbols.size, size) ||
        !fits(names.offset, names.size, size))
      return "it is cut short or damaged (its dynamic symbols cannot be read)";
    break;
  }
  if (symbols.type != dynamic_symbols) return "it has no dynamic symbol table";
  constexpr char info_name[] = "mu_fighter_plugin_info", public_name[] = "mu_public_build";
  const char* problem = "no fighter plugin information (mu_fighter_plugin_info) in it";
  bool is_public = false;
  for (uint64_t offset = 0; fits(offset, sizeof(mac_elf::Sym), symbols.size); offset += sizeof(mac_elf::Sym)) {
    mac_elf::Sym sym{};
    if (!read(symbols.offset + offset, &sym, sizeof sym)) return "it is cut short or damaged (its symbols)";
    if (!sym.shndx || (sym.info & 15) != 1 ||
        !(sym.info >> 4) || (sym.other & 3) == 2) continue;
    if (fits(sym.name, sizeof public_name, names.size)) {
      char name[sizeof info_name];
      const auto length = std::min<uint64_t>(sizeof name, names.size - sym.name);
      if (!read(names.offset + sym.name, name, length)) return "it is cut short or damaged (its symbol names)";
      if (!std::memcmp(name, public_name, sizeof public_name)) is_public = true;
      if (length == sizeof name && !std::memcmp(name, info_name, sizeof info_name)) {
        mac_elf::Shdr data{};
        if (sym.size >= sizeof *out && section(sym.shndx, data) && data.type == program_bits &&
            sym.value >= data.address && fits(data.offset, data.size, size) &&
            fits(sym.value - data.address, sizeof *out, data.size) &&
            read(data.offset + (sym.value - data.address), out, sizeof *out) && out->size >= sizeof *out)
          problem = nullptr;
        else
          problem = "its fighter plugin information is cut short or damaged";
      }
    }
  }
  *public_game = is_public;
  return problem;
}
#endif

#ifdef _WIN32
// The fighter plugins a run would leave out (plugin_gate.h print_info_fields): plugin_signing_keys,
// plugin_test_key, plugin_approvals, plugins_folder and plugins_blocked, from --settings-path and
// --fighters-dir when the command line has them. A function of its own: it holds C++ objects, which
// answer()'s __try cannot (C2712).
__declspec(noinline) static void add_plugin_fields(Text& t) {
  wchar_t exe[MAX_PATH] = {};
  const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) { t.add(",\"plugins_blocked\":null"); return; }
  const std::string fields = plugin_gate::print_info_fields(std::filesystem::path(exe).parent_path());
  t.add(fields.c_str());
}
#endif

static Text& build(bool cpu_supported) {
  static Text t;
  t.size = 0; t.data[0] = 0;
  t.add("{");
  t.field("version"); t.add_string(MELEE_PORT_VERSION);
  t.field("product"); t.add_string(product::kToken);   // stays "Nucleus": programs read it
  t.field("upstream"); t.add_string(product::kUpstreamName);
  t.field("engine"); t.add_string("source");
  t.field("cpu_baseline"); t.add_string(MELEE_CPU_BASELINE_NAME);
  t.field("cpu_supported"); t.add(cpu_supported ? "true" : "false");
  const char* library = nullptr;
  char fighters[1024] = {};
  FighterPluginInfo info{};
  const char* problem = nullptr;   // why the plugin fields are null (game_library_error)
  int public_game = -1;   // unknown: no library read
#ifdef _WIN32
  // The same name source_host.cpp loads (g_dll), beside the program.
  library = lstrcmpA(MELEE_CPU_BASELINE_NAME, "AVX2") == 0 ? "melee_game.dll" : "melee_game_compat.dll";
  wchar_t exe[MAX_PATH] = {};
  const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (n > 0 && n < MAX_PATH) {
    wchar_t* slash = exe;
    for (wchar_t* p = exe; *p; ++p) if (*p == L'\\' || *p == L'/') slash = p + 1;
    *slash = 0;
    wchar_t path[MAX_PATH + 32] = {};
    lstrcpynW(path, exe, MAX_PATH);
    const size_t dir = (size_t)lstrlenW(path);
    for (size_t i = 0; library[i] && dir + i + 1 < sizeof path / sizeof *path; ++i) { path[dir + i] = (wchar_t)library[i]; path[dir + i + 1] = 0; }
    problem = plugin_info(path, &info, &public_game);
    lstrcpynW(path + dir, L"fighters", (int)(sizeof path / sizeof *path - dir));
    utf8(path, fighters, (int)sizeof fighters);
  } else {
    problem = "the program's own folder cannot be read";
  }
#elif defined(__APPLE__)
  library = "melee_game.so";
  problem = plugin_info(mac_host::resources() / library, &info, &public_game);
#elif defined(__linux__)
  library = MELEE_GAME_LIBRARY_NAME;
  std::error_code ec;
  const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec) {
    problem = plugin_info(exe.parent_path() / library, &info, &public_game);
    const auto folder = (exe.parent_path() / "fighters").u8string();
    if (folder.size() < sizeof fighters && Text::valid_utf8(folder.c_str()))
      std::memcpy(fighters, folder.c_str(), folder.size() + 1);
  } else {
    problem = "the program's own folder cannot be read";
  }
#endif
  if (library && !problem) problem = info_problem(info);
  const bool have_info = library && !problem;
  t.field("game_library"); t.add_string(library);
  t.field("plugin_format"); if (have_info) t.add_uint(info.format); else t.add("null");
  t.field("plugin_abi"); t.add_string(have_info ? info.abi : nullptr);
  t.field("linked_fighters");
  if (!have_info) t.add("null");
  else {
    // A comma-separated list in the library; a JSON list here.
    t.add("[");
    char name[128]; size_t at = 0; bool first = true;
    for (const char* p = info.linked;; ++p) {
      if (*p == ',' || *p == 0) {
        name[at] = 0;
        if (at) { if (!first) t.add(","); t.add_string(name); first = false; }
        at = 0;
        if (!*p) break;
      } else if (at + 1 < sizeof name) name[at++] = *p;
    }
    t.add("]");
  }
  t.field("game_library_error"); t.add_string(library ? problem : nullptr);
  t.field("fighters_folder"); t.add_string(fighters[0] ? fighters : nullptr);
  t.field("fighters_dir"); t.add("true");
  t.field("no_crash_dialog"); t.add("true");
  t.field("no_dialogs"); t.add("true");
  t.field("replay_speed"); t.add("true");
  t.field("replay_start"); t.add("true");
  t.field("replay_end"); t.add("true");
#ifdef _WIN32
  t.field("record_video"); t.add("true");
#else
  t.field("record_video"); t.add("false");
#endif
  t.field("public_build"); t.add(host::public_build::kOn ? "true" : "false");
  t.field("game_public_build"); t.add(public_game < 0 ? "null" : public_game ? "true" : "false");
#ifdef _WIN32
  add_plugin_fields(t);
#endif
  t.add("}\n");
  return t;
}

#ifdef _WIN32
static const Text* build_checked(bool supported) {
  try {
    if (host::test_env::agent_copy())
      host::user_data::require_agent_path(std::filesystem::current_path(), "the launch directory");
    return &build(supported);
  } catch (const host::user_data::AgentPathError& error) {
    std::fprintf(stderr, "%s\n", error.what());
    std::fflush(stderr);
    ExitProcess(2);
  }
}
#endif

// Print the object and end the process at once: no static destructor, no other thread, nothing that
// could stop on a message box. Anything that goes wrong while it is put together is answered with
// {"error": ...} and exit code 1, still without a window.
[[noreturn]] void answer() {
  const bool supported = std::strcmp(MELEE_CPU_BASELINE_NAME, "AVX2") != 0 || cpu_has_avx2();
#ifdef _WIN32
  // No Windows error box either (a library that cannot be mapped, a fault): this mode never shows one.
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  const Text* text = nullptr;
  DWORD fault = 0;
  __try {
    // MELEE_TEST_PRINT_INFO_FAULT (port/tests/print_info_test.py): a fault here, to check the answer to one.
    // A test hook, so not in a public build (public_build.h).
    if (!host::public_build::kOn && GetEnvironmentVariableW(L"MELEE_TEST_PRINT_INFO_FAULT", nullptr, 0))
      RaiseException(0xE0000001u, 0, 0, nullptr);
    text = build_checked(supported);
  }
  __except (fault = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) { text = nullptr; }
  if (text) {
    write_out(text->data, text->size);
    TerminateProcess(GetCurrentProcess(), 0);
  }
  char error[160];
  wsprintfA(error, "{\"error\":\"exception %08lX while reading this build's information\"}\n", fault);
  write_out(error, (size_t)lstrlenA(error));
  TerminateProcess(GetCurrentProcess(), 1);
  ExitProcess(1);
#else
  const Text& text = build(supported);
  std::fwrite(text.data, 1, text.size, stdout);
  std::fflush(stdout);
  std::_Exit(0);
#endif
}
}  // namespace print_info

// The command line options that mean nobody is there to answer a message box: hidden and headless
// test runs, --no-dialogs (and its older name --no-crash-dialog), and the one-shot modes a launcher or
// a script runs unattended (--print-info, --version, --help, --prewarm-only, the skin catalog
// commands, --card-self-test). With any of them no start-up refusal, fatal error or crash opens a
// window: each logs, writes its report and exits with its own code (usage()). Read before anything
// else runs (the initialiser slot below on Windows, melee_main elsewhere).
bool means_no_dialogs(const char* a) {
  return host::cli::has_trait_cstr(a, host::cli::kNoDialogs);
}
void turn_dialogs_off() {
  host::g_no_dialogs = true;
  crash_set_dialog(false);
#ifdef _WIN32
  // Nor Windows' own boxes: a missing-disk prompt, the fault report a crash past every handler gets.
  SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
}

#ifdef _WIN32
// The arguments as the C runtime will give them to main, read here before it has: plain ASCII
// options only, so a wide argument is narrowed by dropping anything that is not ASCII.
static void read_early_arguments(bool* print_info, bool* no_dialogs) {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  for (int i = 1; argv && i < argc; ++i) {
    char a[64];
    int n = 0;
    for (const wchar_t* w = argv[i]; *w && n + 1 < (int)sizeof a; ++w) a[n++] = *w < 128 ? (char)*w : '?';
    a[n] = 0;
    if (std::strcmp(a, "--print-info") == 0) *print_info = true;
    if (means_no_dialogs(a)) *no_dialogs = true;
    if (host::cli::takes_value(a)) ++i;
  }
  if (argv) LocalFree(argv);
}

static int __cdecl check_avx2_before_anything_else() {
  bool print_info_wanted = false, no_dialogs = false;
  read_early_arguments(&print_info_wanted, &no_dialogs);
  if (print_info_wanted) print_info::answer();
  if (no_dialogs) turn_dialogs_off();
#ifndef MELEE_NEEDS_AVX2
  return 0;   // built for an older baseline: nothing here to require
#else
  if (cpu_has_avx2()) return 0;
  // Say which processor and which of the four conditions failed. A player who is told "your CPU is
  // too old" and believes otherwise has no way to settle it, and neither do we: this makes the
  // screenshot itself the answer, instead of a round of guessing about what machine it is.
  char brand[64] = "unknown";
  int r[4];
  __cpuid(r, 0x80000000);
  if ((unsigned)r[0] >= 0x80000004u) {
    for (int i = 0; i < 3; ++i) { __cpuid(r, 0x80000002 + i); std::memcpy(brand + i * 16, r, 16); }
    brand[48] = '\0';
  }
  __cpuid(r, 0);
  const int max_leaf = r[0];
  int leaf1[4] = {};
  if (max_leaf >= 1) __cpuid(leaf1, 1);
  const bool osxsave = (leaf1[2] >> 27) & 1, avx = (leaf1[2] >> 28) & 1;
  const unsigned long long xcr0 = osxsave ? _xgetbv(0) : 0;
  int leaf7[4] = {};
  if (max_leaf >= 7) __cpuidex(leaf7, 7, 0);
  const bool avx2 = max_leaf >= 7 && ((leaf7[1] >> 5) & 1);

  // wsprintfA rather than snprintf: this runs from a CRT initialiser slot, before the C runtime
  // has finished setting itself up, and wsprintfA lives in user32 with no such dependency. The
  // last thing this should do is fault inside the code explaining a fault.
  char msg[768];
  wsprintfA(msg,
                PRODUCT_NAME " needs a processor with AVX2, and this one reports that it does not "
                "have it.\n\nAVX2 means Intel Core 4th generation (Haswell, 2013) or newer, or AMD "
                "Ryzen or newer. Every version of " PRODUCT_NAME " has been built for it; older "
                "versions crashed here without a message instead of showing this one.\n\n"
                "Processor: %s\n"
                "AVX: %s   AVX2: %s   OS support: %s\n\n"
                "If you believe this is wrong, send this window to the developer: these four values "
                "say exactly what the processor reported.",
                brand, avx ? "yes" : "no", avx2 ? "yes" : "no",
                (osxsave && (xcr0 & 6) == 6) ? "yes" : "no");
  if (no_dialogs) {   // unattended: the same text on stderr, and the exit code says it
    DWORD written = 0;
    const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (err && err != INVALID_HANDLE_VALUE) { WriteFile(err, msg, (DWORD)lstrlenA(msg), &written, nullptr); WriteFile(err, "\n", 1, &written, nullptr); }
  } else {
    MessageBoxA(nullptr, msg, product::kName, MB_ICONERROR | MB_OK);
  }
  ExitProcess(3);
  return 0;
#endif
}
// External and named to the linker: a static pointer nothing refers to was dropped from the build
// (melee_source.map had no .CRT$XCC section, so this never ran), and with it --print-info.
#pragma section(".CRT$XCC", long, read)
extern "C" __declspec(allocate(".CRT$XCC")) int (__cdecl* const mu_early_guard)() = check_avx2_before_anything_else;
#pragma comment(linker, "/include:mu_early_guard")
#endif

// Built for the Windows subsystem so double-clicking the game does not open a terminal alongside it.
// Anything started from a command line still prints there: this reattaches to the parent console when
// one exists, so `melee_source.exe --help` and scripted runs behave exactly as before.
#ifdef _WIN32
void attach_parent_console() {
  // Never take over output that is already going somewhere. A script running `--version` hands us a
  // pipe, and reopening CONOUT$ over it sends the answer to the terminal instead of back to the
  // caller, which is how this first broke the release packaging.
  const HANDLE existing = GetStdHandle(STD_OUTPUT_HANDLE);
  if (existing && existing != INVALID_HANDLE_VALUE && GetFileType(existing) != FILE_TYPE_UNKNOWN) return;
  if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
  FILE* f = nullptr;
  freopen_s(&f, "CONOUT$", "w", stdout);
  freopen_s(&f, "CONOUT$", "w", stderr);
  freopen_s(&f, "CONIN$", "r", stdin);
}
#endif
