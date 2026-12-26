// The player's own Gecko codes, read from GeckoCodes.ini (Dolphin's format: a [Gecko] section of
// "$Name" headers followed by "XXXXXXXX YYYYYYYY" lines; a [Gecko_Enabled] section is honoured on
// first read). Each code is switched in the PC settings panel.
//
// WHAT CAN WORK HERE
// The game library accepts reads and writes within variables that share the console's layout.
// It supports direct, serial, and statically resolved pointer writes, conditions, and Gecko
// registers. The compiler resolves each address when loading the code (Code::plan). A write into a game function's code also runs there when it
// only makes that function give a fixed answer (set_native_functions below). The addresses follow the console handler's own arithmetic
// (port/slippi_sys/codehandler.bin): a line counts from the pointer in full, but only from the top
// seven bits of the base address, so a base address inside game memory counts as 80000000; 32-bit
// writes and ifs round the address down to a word, 16-bit ifs to a half; a base or pointer store
// (44, 4C) and a register operation on memory (86 with 2) always count their address from the base.
// One thing differs from the handler, which runs every code as one list: here each code starts
// with the base address and the pointer at 80000000 and no condition open, whatever the code
// before it left behind, and an F0 line ends that code only (the note above Compiler in
// user_gecko.cpp). Any other code is listed with the reason, naming the function
// or variable it touches, and cannot be switched on: one that writes or injects PowerPC (C0, C2,
// C6), follows a pointer read from game memory (40, 48), loops or jumps (60 to 68), or compares
// registers (A0 to AE).
// The codes Slippi ships, and the port's own (widescreen, PAL stock icons, screen
// shake), are translated in and do not come from this file; a code made only of their patches is
// shown as built in (native_equivalent).
//
// Imported codes run offline only and are suspended during online sessions and replay playback.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace user_gecko {

// One step of a code on the Source Port, with its address already worked out (Code::plan).
struct Op {
  enum Kind : uint8_t { Write, If, Endif, End, GrSet, GrLoad, GrStore, GrOp, GrOpGr, GrOpMem };
  uint8_t kind = Write;
  uint8_t width = 0;    // bytes read or stored at once: 1, 2 or 4
  uint8_t reg = 0;      // the Gecko register, 0 to 15
  uint8_t aux = 0;      // If: 0 equal, 1 not equal, 2 greater, 3 less; Endif: 1 = then else;
                        // GrSet: 1 = add; GrOp, GrOpGr, GrOpMem: the operation, 0 to 10
  uint32_t addr = 0;    // console address read or written
  uint32_t value = 0;   // Write: where its bytes start in Code::plan_bytes; If: what to compare
                        // with; GrSet, GrOp: the number; GrOpGr: the other register
  uint32_t count = 0;   // Write: how many bytes; If: the mask kept before comparing; Endif: how
                        // many ifs end; GrStore: how many stores in a row
};

struct Code {
  std::string name;
  std::vector<std::string> notes;   // "*" lines under the header
  std::vector<std::pair<uint32_t, uint32_t>> lines;
  bool supported = false;
  std::string reason;               // why not, when unsupported
  bool enabled = false;
  // Keep the saved switch for codes loaded from a shared Gecko file, including unsupported ones.
  bool wanted = false;
  std::vector<Op> plan;             // the Source Port only: what apply() runs each frame
  std::vector<uint8_t> plan_bytes;  // the bytes of the plan's writes, in console order
  bool reads = false;               // the plan reads game variables (ifs, register loads)
  // The Source Port only: bytes the code writes into game functions the host may make "return at
  // once" (gecko_function_patch.h), judged against the disc's main.dol once it can be read; then
  // what each of those functions returns at once while the code is on.
  std::vector<std::pair<uint32_t, uint8_t>> fn_bytes;
  struct FunctionPatch { uint32_t console = 0; uint8_t kind = 0; uint32_t value = 0; };
  std::vector<FunctionPatch> fn_patches;
  bool fn_judged = false;
};

// The Source Port only. A Gecko code that rewrites a game function's PowerPC runs there when the
// rewrite means "this function returns N at once" (blr or li r3,N + blr at its start, or li r3,N
// over the last value a getter computes): the host overwrites the native function's entry with
// that return while the code is on, offline only, and puts the original bytes back otherwise.
// `table` is the game library's list of functions that is safe for (mu_user_gecko_functions,
// shim/mu_gecko_functions.c: never one the compiler copied into its callers), `dol_read` reads the
// disc's main.dol by console address. Codes loaded before are judged now, later ones as they load.
struct NativeFunction { uint32_t console; uint32_t kind; void* native; };
using DolRead = bool (*)(uint32_t console_addr, void* dst, uint32_t size);
void set_native_functions(const NativeFunction* table, uint32_t count, DolRead dol_read);
// Puts every overwritten function back: an online match or a replay is running. apply() makes the
// enabled codes' changes again.
void suspend_function_patches();

// The Source Port only: the game library's mu_user_gecko_write (shim/mu_gecko.c), which stores
// `length` big-endian bytes for console address `console_addr` in the native variable there.
// Returns 1 when stored, 0 when it has no such variable, -1 while a network match is running (the
// game takes no codes then). Until this is set, apply() does nothing on the Source Port.
using NativeWrite = int32_t (*)(uint32_t console_addr, const uint8_t* big_endian_bytes, uint32_t length);
void set_native_writer(NativeWrite write);
// The Source Port only: the game library's mu_user_gecko_read, which fills `length` big-endian
// bytes from the native variable at console address `console_addr`. The same three results as the
// writer. A game library without it leaves this null: a code that reads (an if, a register load)
// is then switched off with that reason the first time it would run.
using NativeRead = int32_t (*)(uint32_t console_addr, uint8_t* big_endian_bytes, uint32_t length);
void set_native_reader(NativeRead read);
// Reads the file (missing is fine: no codes). `enabled_names` are the codes saved as on in the
// settings file; until the panel has saved a choice (`chosen`), the file's [Gecko_Enabled] is used.
// Set once at startup, before settings or CLI files; also covers live edits.
void load(const std::string& path, const std::vector<std::string>& enabled_names, bool chosen);
const std::string& path();
std::vector<Code>& codes();
bool any_enabled();
// The Source Port runs no PowerPC. For one of Slippi's optional codes it carries as C (widescreen,
// screen shake, the L-cancel flash, Lagless FoD), the name of that built-in switch; else null. A
// code is recognised by its lines (the first line of those four, or the table below), never by
// what it is called.
// Also for any code made only of patches the Source Port carries as C (the General Codes, the
// optional codes above, PAL stock icons), matched patch by patch on the address and the exact
// words (kBuiltInUnits in user_gecko_targets.h).
const char* native_equivalent(const Code& c);
// The label native_equivalent gives the always-display hitbox code. On the Source Port, while such a
// code is switched on, the Arcade look shows what its lines would: the attack hitboxes of every
// fighter (and of items, and behind the fighter, when it carries those lines too).
constexpr const char kArcadeHitboxCodeLabel[] = "Show attack hitboxes (VIDEO, Arcade look)";
uint32_t arcade_bits_of_codes();

// Parses a pasted or typed code and appends it, so a player can bring in a code without editing
// GeckoCodes.ini by hand. `body` is the code's hex lines, one "XXXXXXXX YYYYYYYY" pair per line
// (blank lines and "*" note lines are fine and kept); if its first line is "$Name", that name is
// used instead of `name`. Returns empty on success, or why it was refused (a duplicate name, or no
// hex-pair line found). Does not write the file; call save() afterwards.
std::string add(const std::string& name, const std::string& body);
// Removes a code by name. Does not write the file; call save() afterwards.
void remove(const std::string& name);
// Writes every current code back to GeckoCodes.ini, in Dolphin's format, so the file on disk always
// matches what the panel shows (and stays readable by Dolphin or another tool). True on success.
bool save(std::string* error = nullptr);
// Apply enabled codes once per game frame when the host reads pads.
void apply();

// ---- Codes in a network match (gecko_online.h, gecko_session.h). Source Port only.
// The codes this player may offer: switched on, supported, made only of reads and writes of game
// variables (no function rewrites). Name and lines.
struct Offerable { std::string name; std::vector<std::pair<uint32_t, uint32_t>> lines; };
std::vector<Offerable> offerable();
// The game library's writer and reader for agreed codes (mu_user_gecko_write_agreed, ..._read_agreed):
// the same as the others, but they also store during a network match. Only run_agreed uses them.
void set_agreed_writer(NativeWrite write, NativeRead read);
// Whether this game can run a code online (by its lines); why not in *why.
bool can_run(const std::vector<std::pair<uint32_t, uint32_t>>& lines, std::string* why);
// One frame of the codes both players agreed to run, by their lines (the opponent's codes are not
// in this player's list). Each is checked and planned once; one this build cannot run is skipped and
// logged. The other game runs the same list, so both stay in step.
void run_agreed(const std::vector<std::vector<std::pair<uint32_t, uint32_t>>>& codes);

}  // namespace user_gecko
