// Source Port host: Slippi replays. Playback (--replay), the recording of every match, the replay
// viewer's controls, the coach's frame events, a replay's options and content.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "source_host_internal.h"
#include "replay_recording_wait.h"
#include "settings_store.h"
#include "user_data.h"
#include <algorithm>
#include <deque>
#include <fstream>
#include <iterator>
#include <mutex>
#include <utility>
#include <nlohmann/json.hpp>

namespace source_port {
namespace host_internal {

// ---- --replay: Slippi replay playback (host API version 9) ----
// The host side of Slippi's playback: what Dolphin's CEXISlippi answers the playback codes over EXI
// (prepareGameInfo, prepareFrameData, prepareIsStockSteal), in the Legacy port's "normal" mode with
// rollback display off, so the final version of every frame plays. The game side is
// sourceport/game/shim/mu_replay.c. The played-back game is recorded again from the game's own
// pre-frame and post-frame events and written as a .slp to --replay-dir.

// ---- the replay viewer's controls (host/replay_control.h) ----
// The game calls in at the top of every engine frame of the replay's match (mu_replay_frame_begin):
// that is where a pause holds and where speed is paced. Jumping back uses the rollback snapshot
// engine: a state is kept every few seconds at that same point, and a jump restores the newest one
// at or before its target and runs forward from it, unseen and unpaced. The recording of the
// played-back game is put back to where it stood at that state, so frames played again are
// recorded once.

void replay_keep(int32_t frame) {
  if (!g_savestates.active()) begin_native_savestates(replay_control::kMaxKeptStates);
  g_savestates.capture(frame);
  if (g_savestates.has(frame)) g_replay_marks[frame] = g_replay_stream.mark();
  while (!g_replay_marks.empty() && !g_savestates.has(g_replay_marks.begin()->first))
    g_replay_marks.erase(g_replay_marks.begin());
}

int32_t replay_restore(int32_t target) {
  int32_t frame = 0;
  if (!g_savestates.active() || !g_savestates.newest_at_or_before(target, &frame)) return replay_control::kNoFrame;
  const auto mark = g_replay_marks.find(frame);
  if (mark == g_replay_marks.end() || !g_savestates.load_keep(frame)) return replay_control::kNoFrame;
  g_replay_stream.rewind(mark->second);
  g_replay_marks.erase(std::next(mark), g_replay_marks.end());
  gx::mark_discontinuity();   // the next frame shown continues from this older state
  return frame;
}

// MU_CMD_REPLAY_GATE. Phase 0 asks whether to go back. Phase 1 restores with the game timers held.
static void replay_hold_for_live_frame(int32_t frame);

uint8_t replay_gate(int32_t frame, uint8_t phase) {
  if (!g_replay) return MU_REPLAY_GATE_RUN;
  if (phase == 0) {
    const bool watching = replay_control::takeover_port() < 0;
    if (watching) replay_hold_for_live_frame(frame);
    // A recording still being written plays as close to live as it can: a viewer that opened late
    // (an arena watcher's window starts after the game does) runs unpaced and unheard until it is
    // within a frame of the newest one, then plays at normal speed again.
    static bool catching_up = false;
    if (watching && !g_replay->IsProcessingComplete() && !replay_control::status().seeking) {
      const int32_t behind = g_replay->GetLatestIndex() - frame;
      // On the clock the players' games log their frames with ("online frame N wall T"): a test
      // compares the two to see how far behind the match a watcher's window shows it.
      if (frame % 30 == 0 && !catching_up) host::log("replay: live frame %d wall %.3f s", frame, host::now_seconds());
      const bool was = catching_up;
      if (behind > 3) catching_up = true;
      else if (behind <= 1) catching_up = false;
      if (catching_up != was) {
        host::options.fast = catching_up;
        replay_control::set_catching_up(catching_up);   // the way there is not drawn: the window joins live
        if (!catching_up) host::log("replay: caught up with the live game at frame %d", frame);
      }
    } else if (catching_up) {
      catching_up = false;
      host::options.fast = false;
      replay_control::set_catching_up(false);
    }
    return replay_control::gate(frame) == replay_control::Gate::GoBack ? MU_REPLAY_GATE_GO_BACK : MU_REPLAY_GATE_RUN;
  }
  switch (replay_control::go_back()) {
    case replay_control::Gate::Restored: return MU_REPLAY_GATE_RESTORED;
    case replay_control::Gate::RestoredPaused: return MU_REPLAY_GATE_RESTORED_PAUSED;
    default: return MU_REPLAY_GATE_RUN;
  }
}

// The Game Start event's payload, from the file's raw element (the recording reuses it as is).
std::vector<uint8_t> read_replay_event(const std::string& path, uint8_t wanted) {
  std::ifstream f(path, std::ios::binary);
  std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  static const char tag[] = "raw[$U#l";
  auto it = std::search(d.begin(), d.end(), tag, tag + 8);
  if (it == d.end()) return {};
  size_t i = (size_t)(it - d.begin()) + 8 + 4;
  if (i + 2 > d.size() || d[i] != 0x35) return {};
  if (d[i + 1] < 1 || (d[i + 1] - 1) % 3) return {};
  const size_t count = (d[i + 1] - 1) / 3;
  std::array<int32_t, 256> sizes;
  sizes.fill(-1);
  for (size_t k = 0; k < count; ++k) {
    const size_t e = i + 2 + 3 * k;
    if (e + 3 > d.size()) return {};
    sizes[d[e]] = (uint32_t)d[e + 1] << 8 | d[e + 2];
  }
  const uint32_t raw_size = be32(d.data() + i - 4);
  if (raw_size && raw_size > d.size() - i) return {};
  const size_t end = raw_size ? i + raw_size : d.size();
  for (size_t pos = i + 1 + d[i + 1]; pos < end;) {
    const uint8_t command = d[pos++];
    if (sizes[command] < 0 || (size_t)sizes[command] > end - pos) return {};
    const size_t size = (size_t)sizes[command];
    if (command == wanted) return std::vector<uint8_t>(d.begin() + pos, d.begin() + pos + size);
    pos += size;
  }
  return {};
}

// Which of the replay's gameplay codes the native game knows, by injection address.
uint32_t replay_codes(const Slippi::GameSettings& s, uint8_t* ps_frozen_toggle) {
  struct Known { uint32_t address; uint32_t code; const char* name; };
  // UCF 0.8 (Slippi's list until it moved to 0.84, so replays from 2023 and before) patches the same
  // three places as 0.84's dashback, shield drop and tumble, with different code. These say "a UCF"
  // here; which one is settled after the loop, from the 0.84-only codes and the code sizes.
  constexpr uint32_t kUcfShared = 0x80000000u;
  static const Known known[] = {
      {0x800D65EC, MU_REPLAY_CODE_UCF084, "UCF 0.84 DBOOC SquatRv fix"},
      {0x800C9A44, kUcfShared, "UCF dashback"}, {0x8006B460, MU_REPLAY_CODE_UCF084, "UCF pad buffer"},
      {0x8008E54C, MU_REPLAY_CODE_UCF084, "UCF SDI"}, {0x8009A0B8, MU_REPLAY_CODE_UCF084, "UCF shield drop extended"},
      {0x800998A4, kUcfShared, "UCF shield drop"}, {0x80093294, MU_REPLAY_CODE_UCF084, "UCF shield SDI"},
      {0x800908F4, kUcfShared, "UCF tumble"},
      {0x8016E510, MU_REPLAY_CODE_NEUTRAL_SPAWN, "NeutralSpawn"},
      {0x801239A8, MU_REPLAY_CODE_FREEZE_GLITCH, "FreezeGlitchFix"},
      {0x801C154C, MU_REPLAY_CODE_INIT_STAGE_DATA, "Init Stage Data"},
      {0x80068EEC, MU_REPLAY_CODE_INIT_PLAYER_DATA, "Init Player Data"},
      {0x8006A880, MU_REPLAY_CODE_OFFSCREEN_DAMAGE, "BrawlOffscreenDamage"},
      {0x800D4C1C, MU_REPLAY_CODE_DEAD_UP_FALL, "FreezeDeadUpFallPhysics init"},
      {0x800D4D68, MU_REPLAY_CODE_DEAD_UP_FALL, "FreezeDeadUpFallPhysics fall"},
      {0x80080E80, MU_REPLAY_CODE_DEAD_UP_FALL, "FreezeDeadUpFallPhysics model"},
      {0x8021AAE4, MU_REPLAY_CODE_FD_BG_SEED, "FD DesyncProofBGTransformations"},
      {0x801C65C8, MU_REPLAY_CODE_PS_ZERO_BUFFER, "Stadium CustomZeroBuffer"},
      {0x801D4760, MU_REPLAY_CODE_PS_IS_VALID, "Stadium GrPsxIsValid"},
      {0x801D457C, MU_REPLAY_CODE_PS_FROZEN_CHECK, "Stadium IngameCheckIfFrozen"},
      // The older online lists (netplay-old1, 2023): Stadium always frozen, a jump from the start of
      // grStadium_801D4548 to its exit with no toggle of its own.
      {0x801D4578, MU_REPLAY_CODE_PS_FROZEN_CHECK, "Stadium frozen (older online lists)"},
      // Preload Stadium Transformations (Slippi's 2023 core list): the next transformation is rolled
      // and loaded as the countdown starts, not when it ends (grpstadium.c, MU_RC_PS_PRELOAD).
      {0x801D14C8, MU_REPLAY_CODE_PS_PRELOAD, "Stadium preload: init isLoaded"},
      {0x801D45EC, MU_REPLAY_CODE_PS_PRELOAD, "Stadium preload: load transformation"},
      {0x801D460C, MU_REPLAY_CODE_PS_PRELOAD, "Stadium preload: preloaded transition"},
      {0x801D4610, MU_REPLAY_CODE_PS_PRELOAD, "Stadium preload: skip normal decision"},
      {0x801D4724, MU_REPLAY_CODE_PS_PRELOAD, "Stadium preload: skip normal load"},
      {0x801D4F14, MU_REPLAY_CODE_PS_PRELOAD, "Stadium preload: reset isLoaded"},
      {0x800165AC, MU_REPLAY_CODE_PS_FILE_LOAD, "Stadium StadiumFileLoad"},
      // Slippi 3.7.0: two stage states that carried over from the last game are reset at stage init.
      {0x801CD37C, MU_REPLAY_CODE_CASTLE_WIND_RESET, "Reset Castle Wind"},
      {0x801D69B0, MU_REPLAY_CODE_KONGO_LOG_RESET, "Reset Kongo Log Bridge"},
      {0x8008653C, MU_REPLAY_CODE_WHISPY_FIX, "WhispyBlowDirFix"},
      {0x800AC5B8, MU_REPLAY_CODE_NANA_DETERMINISM, "NanaDeterminism"},
      {0x801D24FC, MU_REPLAY_CODE_PS_MONITOR, "PSCameraIndependentMonitor"},
      {0x800DB880, MU_REPLAY_CODE_PREVENT_WOBBLING, "PreventWobbling air"},
      {0x800DBBD4, MU_REPLAY_CODE_PREVENT_WOBBLING, "PreventWobbling ground"},
      {0x8008F090, MU_REPLAY_CODE_PREVENT_WOBBLING, "PreventWobbling check"},
      // Not gameplay: results screen panels, the online static data table, the HUD stock display.
      {0x80179378, 0, nullptr}, {0x8017900C, 0, nullptr}, {0x8017A890, 0, nullptr},
      {0x8000568C, 0, nullptr}, {0x802F84C8, 0, nullptr},
  };
  // The injection lists that say which codes affect gameplay ship with the playback Sys folder.
  std::string sys = host::options.sys_dir;
  for (const char* candidate : {host::options.sys_dir.c_str(), "port/slippi_sys_playback", "SysPlayback"}) {
    if (std::filesystem::exists(std::filesystem::path(candidate) / "Slippi" / "InjectionLists")) { sys = candidate; break; }
  }
  size_t dropped = 0;
  auto kept = slippi::playback::gameplay_codes(s.geckoCodes, sys, &dropped);
  uint32_t codes = 0;
  size_t unknown = 0;
  size_t ucf_dashback_bytes = 0, ucf_shield_drop_bytes = 0;
  for (const auto& c : kept) {
    const Known* k = nullptr;
    for (const auto& e : known) if (e.address == c.address) { k = &e; break; }
    if (!k) {
      ++unknown;
      host::log("replay: code %08X (type %02X, %zu bytes) is not implemented natively; this replay may diverge",
                c.address, c.type, c.bytes.size());
      continue;
    }
    codes |= k->code;
    if (c.address == 0x800C9A44) ucf_dashback_bytes = c.bytes.size();
    if (c.address == 0x800998A4) ucf_shield_drop_bytes = c.bytes.size();
    // IngameCheckIfFrozen keeps its toggle in its own code: b; blrl; .byte toggle.
    if (c.address == 0x801D457C && c.bytes.size() >= 8 + 12) *ps_frozen_toggle = c.bytes[8 + 8];
    // That jump (32 bytes: fmr f31,f1; lis/ori r12,801D4FD8; mtctr; bctr): no toggle, always frozen.
    if (c.address == 0x801D4578 && c.bytes.size() == 32 && c.bytes[0x18] == 0x4E && c.bytes[0x1B] == 0x20) *ps_frozen_toggle = 1;
  }
  // Which UCF the shared sites belong to. 0.84 brings codes of its own (pad buffer, SDI, ...); 0.8's
  // dashback and shield drop are 352 and 312 bytes (External/UCF 0.8, Slippi's list_console_UCF).
  // Anything else is a UCF the native game does not have: said, and the replay plays without one.
  if (codes & kUcfShared) {
    codes &= ~kUcfShared;
    if (codes & MU_REPLAY_CODE_UCF084) {
      // 0.84: the shared sites are its own.
    } else if (ucf_dashback_bytes == 352 && ucf_shield_drop_bytes == 312) {
      codes |= MU_REPLAY_CODE_UCF08;
      host::log("replay: recorded with UCF 0.8 (dashback, shield drop, tumble); played with UCF 0.8");
    } else {
      codes |= MU_REPLAY_CODE_UCF_OTHER;
      ++unknown;
      host::log("replay: recorded with a UCF other than 0.84 or 0.8 (dashback %zu bytes, shield drop %zu bytes); "
                "this replay may diverge", ucf_dashback_bytes, ucf_shield_drop_bytes);
    }
  }
  host::log("replay: code list %zu bytes, %zu gameplay codes kept (%zu denylisted by %s), %zu not native; codes mask %08X",
            s.geckoCodes.size(), kept.size(), dropped, sys.c_str(), unknown, codes);
  return codes;
}

namespace fs = std::filesystem;

struct ReplayDestination {
  fs::path root;
  bool monthly;

  fs::path folder(const std::tm& start) const {
    if (!monthly) return root;
    char month[16];
    std::strftime(month, sizeof month, "%Y-%m", &start);
    return root / month;
  }
};

// Set by configure_replay_output when replay choices are saved. g_replay_saved: where a game the
// player plays is saved (the saved folder, or the launch folder while that is unavailable, with the
// saved monthly choice); g_replay_default: the launch destination, the first fallback.
static std::optional<ReplayDestination> g_replay_saved;
static std::optional<ReplayDestination> g_replay_default;
static fs::path g_replay_data_folder;
enum class Recording { Online, Offline, BroadcastOnly };
static Recording g_recording = Recording::Online;
static Recording g_offline_mode = Recording::Offline;
static bool g_replay_folder_unavailable = false;   // the saved folder was unavailable at the start
// KeptUnfinished: no folder took the replay under its name, and it was kept as its .part.
enum class SaveNotice : uint8_t { SavedToDefault = 1, Failed = 2, KeptUnfinished = 3 };
static std::mutex g_replay_notice_mutex;
static std::deque<SaveNotice> g_replay_notices;
static bool g_replay_fallback_reported = false;

static void queue_replay_save_notice(SaveNotice notice) {
  std::lock_guard<std::mutex> lock(g_replay_notice_mutex);
  if (notice == SaveNotice::SavedToDefault) {
    if (g_replay_fallback_reported) return;
    g_replay_fallback_reported = true;
  }
  g_replay_notices.push_back(notice);
}

uint8_t take_replay_save_notice() {
  std::lock_guard<std::mutex> lock(g_replay_notice_mutex);
  if (g_replay_notices.empty()) return 0;
  const auto notice = g_replay_notices.front();
  g_replay_notices.pop_front();
  return static_cast<uint8_t>(notice);
}

// The recording under its real name while its file is closed (replay_closing): set as it is named,
// cleared once its file is closed. The crash report reads it, from a signal handler on Linux.
static char g_closing_path[1024];
static std::atomic<int64_t> g_closing_since_ms{0};   // the steady clock's ms when it was named; 0: none
static net_trace::FileId g_replay_trace_id = 0;
static int64_t steady_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
bool replay_closing(const char** path, unsigned* seconds) {
  const int64_t since = g_closing_since_ms.load();
  if (!since) return false;
  const int64_t now = steady_ms();
  *path = g_closing_path;
  *seconds = (unsigned)((now > since ? now - since : 0) / 1000);
  return true;
}

// One replay into `dir` under `name` (or the next free name). saved: it is there under its .slp name
// (`out`). kept: a whole file that could not take its name, left as that .part: never removed here,
// since it can be the only copy (write_replay_recording removes it once a finished copy is confirmed).
struct ReplayWrite {
  bool saved = false;
  fs::path out, kept;
};
static ReplayWrite write_replay_file(const fs::path& dir, const std::string& name, const std::vector<uint8_t>& file,
                                     bool report_closing) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  // The file is written under a name of its own (".part") and takes its real name only when it is
  // whole, so a save cut off (a crashed match's save past its 15 s, the process ended mid-write) leaves
  // no empty or partial Game_*.slp. Nothing in the program reads a recording while it is written.
  // Windows lets other programs read it, never write or delete it, while it is open here: from its
  // rename to its close (the Tracker, Slippi Launcher or a folder watcher opening a new Game_*.slp at
  // once), all its bytes are written already. Such a reader must share writing and deleting with this
  // handle, as Node's (Slippi Launcher's) and Rust's opens do. Exclusive creation, and a rename that never replaces a file,
  // keep quick successive matches (or two clients) from overwriting a recording with the same
  // second-resolution timestamp.
  const std::string stem = name.substr(0, name.size() - 4);
  const auto named = [&](unsigned suffix) {
    return std::filesystem::path(dir) / (suffix ? stem + "_" + std::to_string(suffix) + ".slp" : name);
  };
  // CREATE_NEW and a rename onto a file say ERROR_FILE_EXISTS or ERROR_ALREADY_EXISTS (Linux: the latter).
  const auto taken = [](DWORD error) { return error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS; };
  unsigned suffix = 0;
  std::filesystem::path out = named(0), part;
  HANDLE handle = INVALID_HANDLE_VALUE;
#ifdef _WIN32
  constexpr DWORD kAccess = GENERIC_WRITE | DELETE;   // DELETE: renamed through this handle (below)
#else
  constexpr DWORD kAccess = GENERIC_WRITE;
#endif
  for (; suffix < 10000; ++suffix) {
    out = named(suffix);
    if (std::filesystem::exists(out, ec)) continue;
    part = out;
    part += ".part";
    handle = CreateFileW(part.c_str(), kAccess, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE || !taken(GetLastError())) break;
  }
  if (handle != INVALID_HANDLE_VALUE) {
    const auto began = std::chrono::steady_clock::now();
    // Tests: MELEE_TEST_REPLAY_WRITE_DELAY_MS=N makes the disk this slow (a match must not wait on it).
    if (const char* slow = host::test_env::getenv("MELEE_TEST_REPLAY_WRITE_DELAY_MS"))
      std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(slow)));
    DWORD written = 0;
    const bool ok = WriteFile(handle, file.data(), (DWORD)file.size(), &written, nullptr) && written == file.size();
    // Linux and macOS: on disk before it takes its name (port/linux/compat FlushFileBuffers: fsync). On a
    // network folder the bytes otherwise reach the server only at the close, after the name, and a
    // computer reading the folder then could open a cut replay; a power cut could leave the name on a
    // cut file too. A flush that fails is a failed write: the file keeps its .part name, and the log
    // says why (below).
    bool flushed = true;
    DWORD flush_error = 0;
#ifndef _WIN32
    if (ok && !FlushFileBuffers(handle)) {
      flushed = false;
      flush_error = GetLastError();
    }
#endif
    // Whole: it takes its name now, while it is still open. The close can be the slow part (antivirus
    // checks the file as it closes: the 8.5 s saves), and a save cut off there (a crashed match's past
    // its 15 s, a host::die's 2 s) had left a whole replay as .part, listed nowhere. Windows renames it
    // through the handle; Linux and macOS rename an open file by its name (a rename that never replaces
    // a file there too: port/linux/compat MoveFileExA). Its own name, or the next free one if another
    // recording took that meanwhile. A scanner that holds the file can refuse the rename for a moment:
    // tried again for up to 2 s.
    const auto rename_open = [&](const std::filesystem::path& to) {
#ifdef _WIN32
      const std::wstring target = to.wstring();
      std::vector<uint8_t> buffer(sizeof(FILE_RENAME_INFO) + (target.size() + 1) * sizeof(wchar_t), 0);
      auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
      info->ReplaceIfExists = FALSE;
      info->RootDirectory = nullptr;
      info->FileNameLength = (DWORD)(target.size() * sizeof(wchar_t));
      std::memcpy(info->FileName, target.c_str(), info->FileNameLength);
      return SetFileInformationByHandle(handle, FileRenameInfo, info, (DWORD)buffer.size()) != 0;
#else
      return MoveFileExW(part.c_str(), to.c_str(), 0) != 0;
#endif
    };
    bool renamed = false;
    DWORD rename_error = 0;
    for (unsigned next = suffix, tries = 0; ok && flushed && next < 10000 && tries < 20;) {
      out = named(next);
      if (rename_open(out)) { renamed = true; break; }
      rename_error = GetLastError();
      if (taken(rename_error)) { ++next; continue; }
      if (rename_error != ERROR_SHARING_VIOLATION && rename_error != ERROR_ACCESS_DENIED) break;
      ++tries;
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    // Only the synchronous save of the interrupted match supplies crash-report status.
    const auto closing = std::chrono::steady_clock::now();
    if (report_closing && renamed) {
      const std::string path = out.u8string();
      std::snprintf(g_closing_path, sizeof g_closing_path, "%s", path.c_str());
      const int64_t named_at = steady_ms();
      g_closing_since_ms.store(named_at > 0 ? named_at : 1);
    }
    // Tests: MELEE_TEST_REPLAY_CLOSE_DELAY_MS=N makes the close this slow (antivirus checking the file).
    if (const char* slow = host::test_env::getenv("MELEE_TEST_REPLAY_CLOSE_DELAY_MS"))
      std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(slow)));
    const bool closed = CloseHandle(handle) != 0;
    const DWORD close_error = closed ? 0 : GetLastError();
    if (report_closing && renamed) g_closing_since_ms.store(0);
    const auto done = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(done - began).count();
    const double close_s = std::chrono::duration<double>(done - closing).count();
    if (renamed) {
      // Its bytes were written (and on Linux and macOS flushed) before it was named, so a close that
      // reports an error does not unmake it; the line says so.
      char close_note[96] = "";
      if (!closed)
        std::snprintf(close_note, sizeof close_note, "; closing its file reported error %lu",
                      (unsigned long)close_error);   // DWORD is unsigned int in port/linux/compat
      else if (close_s >= 1.0)
        std::snprintf(close_note, sizeof close_note, "; closing its file took %.1f s", close_s);
      host::log("replay: recording written to %s (%zu bytes, %.0f ms%s)", out.u8string().c_str(), file.size(), ms,
                close_note);
      return {true, out, {}};
    }
    if (ok && !flushed) {   // its bytes may not be on disk: not named, kept as .part
      host::log("replay: recording kept as %s: it could not be flushed to disk (error %lu), so it was not named %s "
                "(%zu bytes, %.0f ms)", part.u8string().c_str(), (unsigned long)flush_error, out.u8string().c_str(),
                file.size(), ms);
      return {false, out, part};
    }
    if (ok && closed) {   // whole, under the name it was written as: kept there
      host::log("replay: recording kept as %s: it could not be named %s (error %lu) (%zu bytes, %.0f ms)",
                part.u8string().c_str(), out.u8string().c_str(), (unsigned long)rename_error, file.size(), ms);
      return {false, out, part};
    }
    DeleteFileW(part.c_str());   // not whole: no partial file is left
    host::log("replay: write failed for %s (%zu bytes, %.0f ms)", out.u8string().c_str(), file.size(), ms);
    return {false, out, {}};
  }
  const DWORD error = GetLastError();
  host::log("replay: cannot write %s (error %lu)", (part.empty() ? out : part).u8string().c_str(),
            (unsigned long)error);
  return {false, out, {}};
}

// A replay saved under its name after one or more folders kept it as .part: those go once the saved
// file reads back with the same bytes. One that cannot be removed (read-only: error 5) is a second
// copy beside the saved one, said in one line; nothing is lost.
static void remove_kept_parts(const std::vector<fs::path>& kept, const fs::path& saved, const std::vector<uint8_t>& file) {
  std::vector<uint8_t> back;
  {
    std::ifstream in(saved, std::ios::binary);
    if (in) back.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (!in || in.bad()) back.clear();
  }
  if (back != file) {
    host::log("replay: %s did not read back as written; its unfinished copies are kept", saved.u8string().c_str());
    return;
  }
  for (const fs::path& part : kept) {
    if (DeleteFileW(part.c_str())) {
      host::log("replay: removed %s, an unfinished copy of %s", part.u8string().c_str(), saved.u8string().c_str());
      continue;
    }
    host::log("replay: %s could not be removed (error %lu); it stays as a second copy of %s",
              part.u8string().c_str(), (unsigned long)GetLastError(), saved.u8string().c_str());
  }
}

// in_background (the match's end, at GAME!): the file is written on a thread of its own, so the game
// never waits on the disk there. A 4 to 8 MB replay took players 120 ms to 8.5 s to save (the file
// checked by antivirus as it closes), and an online opponent's game gave up on the stalled one.
// Quitting or crashing saves the current match synchronously. Process exit still waits for pending
// writes to finish; the game and each save carry their own recording and trace state.
void write_replay_recording(bool in_background) {
  if (g_replay_written || !g_replay_stream.active()) return;
  const net_trace::FileId trace = g_replay_trace_id;
  g_replay_trace_id = 0;
  // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
  if (g_replay_squad) {
    g_replay_written = true; // handled: later flushes must not log this recording again
    host::log("replay: not kept: Squad Strike swaps cannot be played back yet");
    net_trace::replay_finished(trace, nullptr, !in_background);
    return;
  }
  if (g_recording == Recording::BroadcastOnly) return;
  if (g_recording == Recording::Offline && !g_replay_stream.has_players()) return;
  // The replay viewer saves only a game the player took part in (a takeover); a replay only watched is
  // already on disk, and saving it again left a copy per watch (replay_control::took_over).
  // MELEE_REPLAY_SAVE_WATCHED=1 keeps the copy: tools/replay_compare.py checks the viewer against it.
  static const bool save_watched = [] { const char* v = host::test_env::getenv("MELEE_REPLAY_SAVE_WATCHED"); return v && *v == '1'; }();
  if (g_replaying && !replay_control::took_over() && !save_watched) {
    g_replay_written = true;
    host::log("replay: watched only, no copy saved");
    return;
  }
  // Closing the window mid-match bypasses the scene exit. Append directly:
  // dispatching Game End through h_replay_event would start another save.
  if ((g_replaying || g_recording == Recording::Offline) && !g_replay_stream.ended()) {
    const uint8_t no_contest[] = {7, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    g_replay_stream.append(0x39, no_contest, sizeof no_contest);
  }
  // Named by the game's start, as Dolphin names the file when the game creates it.
  std::time_t now = g_replay_stream.start_time() ? (std::time_t)g_replay_stream.start_time() : std::time(nullptr);
  std::tm tm{};
  localtime_s(&tm, &now);
  char name[64];
  std::strftime(name, sizeof name, "Game_%Y%m%dT%H%M%S.slp", &tm);
  // A game the player plays, a replay taken over included, goes to the saved destination
  // (configure_replay_output). The watched copy (MELEE_REPLAY_SAVE_WATCHED) stays with the launch's.
  const bool watched = g_replaying && !replay_control::took_over();
  const ReplayDestination destination = !watched && g_replay_saved ? *g_replay_saved :
      ReplayDestination{fs::u8path(host::options.replay_dir), host::options.replay_month_folders};
  std::vector<fs::path> folders{destination.folder(tm)};
  // If that cannot be written, the same bytes go to the normal launch destination (including its
  // monthly setting), then to the game's own flat Replays folder.
  if (!watched && g_replay_default)
    for (const fs::path& next : {g_replay_default->folder(tm), g_replay_data_folder})
      if (!next.empty() && std::find(folders.begin(), folders.end(), next) == folders.end()) folders.push_back(next);
  // The saved folder was unavailable at the start (a drive not plugged in): its replays are saved to
  // the default folder from the first, and the player is told so once, as for a save that fell back.
  const bool diverted = !watched && g_replay_saved && g_replay_folder_unavailable;
  // This recording is taken from here: a later call (the menu, quitting) does not write it again.
  g_replay_written = true;
  // Hand off the stream itself so copying a long match into UBJSON also runs on the writer.
  auto write = [stream = std::exchange(g_replay_stream, {}), folders = std::move(folders),
                diverted, name = std::string(name), trace, in_background]() {
    const auto file = stream.encode();
    if (file.empty()) {
      host::log("replay: recording failed: %s", stream.error().c_str());
      queue_replay_save_notice(SaveNotice::Failed);
      net_trace::replay_finished(trace, nullptr, !in_background);
      return;
    }
    // A whole file a folder could not name stays as its .part until another folder has the replay
    // under its name with the same bytes: the only copy is never removed.
    std::vector<fs::path> kept;
    for (size_t i = 0; i < folders.size(); ++i) {
      const ReplayWrite result = write_replay_file(folders[i], name, file, !in_background);
      if (!result.saved) {
        if (!result.kept.empty()) kept.push_back(result.kept);
        continue;
      }
      if (!kept.empty()) remove_kept_parts(kept, result.out, file);
      if (i > 0 || diverted) queue_replay_save_notice(SaveNotice::SavedToDefault);
      net_trace::replay_finished(trace, result.out.u8string().c_str(), !in_background);
      return;
    }
    if (!kept.empty()) host::log("replay: no folder took the replay under its name; it is kept as %s", kept.front().u8string().c_str());
    queue_replay_save_notice(kept.empty() ? SaveNotice::Failed : SaveNotice::KeptUnfinished);
    net_trace::replay_finished(trace, nullptr, !in_background);
  };
  if (!in_background) {
    write();
    net_trace::flush_file_work(trace);
    return;
  }
  host::file_write_begin();
  std::thread([write = std::move(write), trace]() mutable {
    write();
    net_trace::flush_file_work(trace);
    host::file_write_end();
  }).detach();
}

// The replay being played was refused before its match (h_stop): the recording begun from its Game
// Start would hold no frames, so it is not written.
void drop_replay_recording() {
  if (g_replay_written || !g_replay_stream.active()) return;
  g_replay_written = true;
  cancel_replay_stage();
  host::log("replay: no recording written: the match was not started");
}

const MuReplayStart* h_replay_start() { return g_replay ? &g_replay_start : nullptr; }

// A recording with no Game End that gets no more frames: removed, or not growing with nothing
// writing it, or not growing for a minute where that cannot be told (replay_recording_wait.h).
static replay_file::RecordingWait g_recording_wait;
static bool replay_recording_abandoned() { return g_recording_wait.over(g_replay_path, host::now_seconds()); }

// WAIT for a frame that has not arrived yet, unless the recording was abandoned (above).
static int32_t replay_wait_or_end(int32_t frame) {
  if (!replay_recording_abandoned()) return MU_REPLAY_WAIT;
  host::log("replay: %s stops at frame %d with no Game End (%s); playback ends there",
            g_replay_path.c_str(), frame - 1, g_recording_wait.reason());
  return MU_REPLAY_TERMINATE;
}

// A frame in the file that can be played: all of its inputs arrived and it is final.
static const Slippi::FrameData* replay_playable_frame(int32_t frame) {
  if (!g_replay->DoesFrameExist(frame)) return nullptr;
  const auto* data = g_replay->GetFrame(frame);
  if (g_replay->IsProcessingComplete()) return data;
  if (!data->inputsFullyFetched) return nullptr;
  const auto v = g_replay->GetVersion();
  const bool has_finalized = v[0] > 3 || (v[0] == 3 && v[1] >= 7);
  return !has_finalized || g_replay->GetLastFinalizedFrame() >= frame ? data : nullptr;
}

static bool replay_frame_ready(int32_t frame) {
  return replay_playable_frame(frame) || g_replay->IsProcessingComplete();
}

// Top of a frame, where a pause holds (replay_gate): a live recording's next frame is waited for
// here, the way Dolphin's mirror mode stops the game until the frame arrives. The fetch would
// otherwise answer WAIT and the match would run that frame with no one's inputs, and every frame
// after it would be one behind (an arena watcher's viewer that caught up with the live game).
static void replay_hold_for_live_frame(int32_t frame) {
  if (replay_frame_ready(frame)) return;
  const double started = host::now_seconds();
  bool told = false;
  while (!host::exit_requested() && !replay_frame_ready(frame) && !replay_recording_abandoned()) {
    if (!told && host::now_seconds() - started > 1.0) {
      std::error_code ec;
      const auto size = std::filesystem::file_size(std::filesystem::u8path(g_replay_path), ec);
      host::log("replay: waiting for frame %d of %s (read to frame %d, %llu bytes on disk)", frame,
                g_replay_path.c_str(), g_replay->GetLatestIndex(), ec ? 0ull : (unsigned long long)size);
      told = true;
    }
    if (host::g_has_window) host::window_pump();   // the simulation thread owns the window only without the render thread
    { host::perf::Scope wait_cost(host::perf::Stage::Wait); Sleep(4); }
  }
  if (told) host::log("replay: frame %d came after %.1f s", frame, host::now_seconds() - started);
}

void h_replay_frame(int32_t frame, MuReplayFrame* out) {
  *out = MuReplayFrame{};
  if (!g_replay) { out->result = MU_REPLAY_TERMINATE; return; }
  const int live = replay_control::takeover_port();
  if (live >= 0) out->live_ports = 1u << live;
  // A replay still being written (a live broadcast the Slippi Launcher saves as it arrives) has no
  // Game End yet: a frame that is not there, not fully received or not yet finalized is waited for,
  // as Dolphin's mirror mode does. Once Game End is read, a missing frame ends playback.
  const Slippi::FrameData* f = replay_playable_frame(frame);
  if (!f) {
    replay_control::note_input_frame(replay_control::kNoFrame);
    // A live attempt can play on with no recorded inputs for the other fighters.
    out->result = live >= 0 ? MU_REPLAY_CONTINUE :
        g_replay->IsProcessingComplete() ? MU_REPLAY_TERMINATE : replay_wait_or_end(frame);
    return;
  }
  out->result = MU_REPLAY_CONTINUE;
  replay_control::note_input_frame(frame);
  out->seed_exists = live < 0 && f->randomSeedExists ? 1 : 0;
  out->seed = f->randomSeed;
  for (uint8_t port = 0; port < 4; ++port) {
    for (int follower = 0; follower < 2; ++follower) {
      const auto& source = follower ? f->followers : f->players;
      auto it = source.find(port);
      if (it == source.end()) continue;
      const Slippi::PlayerFrameData& d = it->second;
      MuReplayCharacter& c = out->character[port][follower];
      c.present = 1;
      c.random_seed = d.randomSeed;
      c.joystick_x = d.joystickX; c.joystick_y = d.joystickY; c.cstick_x = d.cstickX; c.cstick_y = d.cstickY;
      c.trigger = d.trigger;
      c.buttons = d.buttons;
      c.x = d.locationX; c.y = d.locationY; c.facing = d.facingDirection;
      c.action_state = d.animation;
      c.percent = d.percent;
      c.joystick_x_raw = d.joystickXRaw; c.joystick_y_raw = d.joystickYRaw;
      c.cstick_x_raw = d.cstickXRaw; c.cstick_y_raw = d.cstickYRaw;
    }
  }
}

int32_t h_replay_stock_steal(int32_t frame, int32_t port) {
  if (!g_replay || !g_replay->DoesFrameExist(frame)) return 0;
  return g_replay->GetFrame(frame)->players.count((uint8_t)port) ? 1 : 0;
}

// A peer-to-peer match (--p2p-*) is handed its fighters on the command line: no online select screen
// names its added ones (slippi_online.cpp, online_fighters::set_match). Named here from its Game Start
// instead: each player whose id is a fighter of the roster this run serves (installed fighters, no m-ex
// disc), as "<content SHA-256 hex> <name>", the hash all zero when this machine has none for it (one
// not offered online, as a fighter with code of its own). So the recording says it was played with
// installed fighters, and a replay of it is refused as one (check_replay_content) instead of being
// played with a Mods folder disc whose added fighters have the same numbers.
static std::map<uint8_t, std::string> p2p_match_fighters(const std::vector<uint8_t>& start) {
  namespace of = host::online_fighters;
  std::map<uint8_t, std::string> named;
  const auto& roster = host::roster::fighters();
  for (uint8_t port = 0; port < 4; ++port) {
    const size_t at = 0x64 + 0x24 * (size_t)port;   // after the version and the rules: character, slot type
    if (at + 1 >= start.size() || start[at + 1] == 3) continue;   // slot type 3: no player
    const int k = (int)start[at] - kRetailPlayableFighters;
    if (k < 0 || k >= (int)std::min<size_t>(roster.size(), of::cw::kMaxFighters)) continue;
    of::cw::Sha256 content{};
    of::content_of(start[at], &content);
    std::string name;
    for (const char c : roster[(size_t)k].name)
      if (c >= 0x20 && c < 0x7F && name.size() < 24) name += c;
    named[port] = of::cw::hex(content) + " " + (name.empty() ? std::string("added fighter") : name);
  }
  return named;
}

static std::string match_stage_metadata() {
  MuStageIdentity identity{};
  MuStageBase base{};
  if (mu_content_match_stage(&identity, &base) != MU_CONTENT_OK) return {};
  const auto stage = slippi::content_wire::to_wire_stage(identity);
  return std::string(base.path) + " " + slippi::content_wire::hex(stage.content) + " " + stage.name;
}

void h_replay_event(uint8_t command, const uint8_t* payload, uint32_t size) {
  if (!g_replay && command == 0x36) {
    write_replay_recording(true);
    // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
    // Save/skip the PREVIOUS recording before replacing its policy with this match's.
    g_replay_squad = g_squad_replay_pending;
    g_squad_replay_pending = false;
    // Squad Strike in Direct: kept, with the setup it was played with (set after begin_slippi below).
    const std::vector<uint8_t> squad_setup = std::move(g_squad_replay_setup_pending);
    g_squad_replay_setup_pending.clear();
    // Game Start payload offsets (the payload has no command byte): 0x1A3 major scene, 0x2BD the
    // online match id. The game fills the names, codes, match id, game and tiebreak numbers in.
    const std::vector<uint8_t> start(payload, payload + size);
    const bool online = size >= 0x2F8 && (start[0x1A3] == 0x08 || start[0x2BD] != 0);
    std::vector<uint8_t> codes;
    if (online) {
      codes.assign(std::begin(native_online_recording_codes), std::end(native_online_recording_codes));
    } else if (!host::options.vanilla_game) {
      codes.assign(std::begin(native_recording_codes), std::end(native_recording_codes));
    } else {
      codes = {0xFF, 0, 0, 0, 0, 0, 0, 0};
    }
    g_replay_written = false;
    g_recording = online ? Recording::Online : g_offline_mode;
    g_replay_stream.set_feature_options2(online ? 0u : h_game_options2());
    g_replay_stream.set_feature_options3(online ? 0u : h_game_options3());   // CPU training options, likewise
    // The CPU AI picker's choices this match ran with (command 0xE7 op 2, sent before this event).
    g_replay_stream.set_cpu_ai(online || host::gameplay::vanilla_only() ? 0u : g_cpu_ai_match);
    // Added fighters online: which package each port played, by content hash (the ids are local).
    // A Slippi online match's come from its select screen, a peer-to-peer match's from its Game Start.
    g_replay_stream.set_nucleus_fighters(!online ? std::map<uint8_t, std::string>{}
                                         : source_p2p::requested() ? p2p_match_fighters(start)
                                                                   : host::online_fighters::match_fighters());
    slippi::NativeReplayStream::FighterPlugins plugins;
    for (uint8_t port = 0; port < 4; ++port) {
      const size_t at = 0x64 + 0x24 * size_t(port);
      if (at + 1 >= start.size() || start[at + 1] == 3) continue;
      auto plugin = roster_plugin(start[at]);
      if (plugin.sha256.empty()) continue;
      plugins.emplace(port, std::move(plugin));
    }
    const std::string nucleus_stage = match_stage_metadata();
    g_replay_stream.set_nucleus_stage(nucleus_stage);
    // Online: each player's display name and connect code in the metadata (players.<port>.names),
    // as Dolphin writes them; offline none, as Dolphin.
    {
      std::map<uint8_t, slippi::NativeReplayStream::PlayerName> names;
      if (online) {
        const auto players = slippi::online::recording_names();
        for (uint8_t port = 0; port < 4; ++port)
          if (!players[port].display_name.empty() || !players[port].connect_code.empty())
            names[port] = {players[port].display_name, players[port].connect_code};
      }
      g_replay_stream.set_player_names(std::move(names));
    }
    // The spectator server (Slippi Dolphin's): start_game, then the command table and every event
    // as recorded, then end_game after Game End, the order Dolphin's DMAWrite sends them.
    // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
    if (g_replay_squad || !squad_setup.empty()) {
      g_replay_stream.set_event_sink(nullptr);
      host::log("spectate: not streamed: Squad Strike swaps cannot be watched yet");
    } else if (!online && !slippi::spectate::running()) {
      g_replay_stream.set_event_sink(nullptr);
    } else {
      slippi::spectate::start_game();
      g_replay_stream.set_event_sink([online, nucleus_stage](const uint8_t* data, uint32_t size) {
        if (online) slippi::online::record_report_event(data, size, nucleus_stage);
        slippi::spectate::write(data, size);
      });
    // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
    }
    if (!g_replay_stream.begin_slippi(start, codes, (int64_t)std::time(nullptr))) {
      host::log("replay: cannot start native recording: %s", g_replay_stream.error().c_str());
      // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
      if (!g_replay_squad && squad_setup.empty())
      slippi::spectate::end_game();
    }
    else if (online) {
      if (!source_p2p::requested()) g_replay_trace_id = net_trace::recording_started();
      host::log("replay: recording online game %u (tiebreak %u)", read_be32(start.data() + 0x2F0),
                read_be32(start.data() + 0x2F4));
    }
    g_replay_stream.set_fighter_plugins(std::move(plugins));
    g_replay_stream.set_squad_setup(squad_setup);   // "muSquad", for this recording only
    if (!squad_setup.empty()) host::log("replay: Squad Strike in Direct, its setup kept in the replay (%zu bytes)", squad_setup.size());
    return;
  }
  // Dolphin closes the file at the Game End event; what the game still sends is not recorded.
  if (!g_replay && (!g_replay_stream.active() || g_replay_stream.ended())) return;
  if (!g_replay_stream.append(command, payload, size))
    host::log("replay: cannot record event %02X: %s", command, g_replay_stream.error().c_str());
  if (!g_replay && command == 0x39) {
    // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
    if (!g_replay_squad && g_replay_stream.squad_setup().empty())   // a squad match was never streamed
    slippi::spectate::end_game();
    write_replay_recording(true);   // at GAME!: the disk is not waited on
  }
}

void h_replay_finished() {
  if (!g_replay) {
    write_replay_recording(true);
    return; // An ordinary VS match returns to the menu, ready to record the next match.
  }
  host::log("replay: playback finished");
  if (g_savestates.active() && !g_replay_marks.empty())
    host::log("replay: %zu states were kept for jumping back (%zu MB)", g_savestates.kept(), g_savestates.pool_bytes() >> 20);
  replay_control::end();
  if (g_replay_game_end.empty()) g_replay_game_end = read_replay_event(g_replay_path, 0x39);   // a live file gets it last
  if (replay_control::takeover_port() < 0 && !g_replay_game_end.empty() &&
      g_replay_stream.last_frame() >= g_replay->GetLatestIndex())
    h_replay_event(0x39, g_replay_game_end.data(), (uint32_t)g_replay_game_end.size());
  write_replay_recording();
  host::set_replay_viewing(false);   // played to its end: a launcher may start the next queued replay
  const bool reached = replay_control::launch_range_reached();
  if (!reached) {
    std::fprintf(stderr, "Replay ended before drawing the requested frame range\n");
    host::log("replay: ended before drawing the requested frame range");
  }
  host::request_exit(reached ? 0 : 2);
}

static std::array<int, 6> last_logged_defense;

// MU_CMD_REPLAY_DEFENSE, from h_slippi_command (source_host.cpp).
bool replay_defense_command(std::vector<uint8_t>& reply) {
  // The Opponent setting (gx/practice_menu.h): smart defense, no DI or techs, the Practice CPU's own
  // settings, or nothing (follow the recording).
  const int defense = replay_control::defense();
  if (defense == 3) {
    last_logged_defense.fill(-1);
    return true;
  }
  MuPcConfig cfg = practice_cpu::config();
  if (defense == 0) {
    // Smart: every defensive option (shield, dodges, out of shield, DI and SDI, techs, getups,
    // escaping after hitstun, the ledge), and it never starts an attack in neutral.
    mu_pc_defaults(&cfg);
    cfg.aggression = 0;
    for (auto& v : cfg.move_odds) v = 0;
    cfg.move_odds[MU_PC_MOVE_STAND] = 100;
    cfg.sdi_amount = 2;
  } else if (defense == 1) {
    mu_pc_preset(1, &cfg);   // stands still and only reacts to being hit
    for (auto& v : cfg.di_odds) v = 0;
    cfg.di_odds[MU_PC_DI_NONE] = 100;
    for (auto& v : cfg.tech_odds) v = 0;
    cfg.tech_odds[MU_PC_TECH_MISS] = 100;
  }
  cfg.enabled = 1;
  const std::array<int, 6> current = {
      defense, cfg.aggression, cfg.tech_odds[0], cfg.tech_odds[1], cfg.tech_odds[2], cfg.tech_odds[3]};
  if (last_logged_defense != current) {
    last_logged_defense = current;
    host::log("replay: the opponent defends (setting %d, aggression %d, techs %d %d %d %d)", defense, cfg.aggression,
              cfg.tech_odds[0], cfg.tech_odds[1], cfg.tech_odds[2], cfg.tech_odds[3]);
  }
  const auto* bytes = reinterpret_cast<const uint8_t*>(&cfg);
  reply.assign(bytes, bytes + sizeof cfg);
  return true;
}

// MU_CMD_FRAME_EVENT, from h_slippi_command (source_host.cpp).
bool frame_event_command(const uint8_t* p, uint32_t n) {
  replay_coach::Event e;
  if (replay_coach::parse(p, n, e)) {
    replay_coach::add(e);
    static const bool log_events = host::test_env::getenv("MELEE_TEST_COACH_LOG") != nullptr;   // tests
    if (log_events) {
      const replay_coach::Readout r = replay_coach::readout(e);
      host::log("coach: frame %d P%d %s %s %s | %s (move %d)", e.frame, e.actor + 1, r.head.c_str(), r.value.c_str(),
                r.detail.c_str(), replay_coach::advice(e).c_str(), e.move);
    }
  }
  return true;
}

}  // namespace host_internal

void configure_replay_output(const gx::RenderOptions& settings, bool playback) {
  auto& options = host::options;
  // Recompute before loading the game library, even on a restart that inherited
  // the last process's mode. --record-native has already overridden the setting.
  if (!playback) {
    host_internal::g_offline_mode = settings.replay_offline ? host_internal::Recording::Offline
                                                          : host_internal::Recording::BroadcastOnly;
    const char* mode = settings.replay_offline ? "1" : settings.slippi_spectator ? "2" : "0";
    _putenv_s("MELEE_SOURCE_RECORD", mode);
    SetEnvironmentVariableA("MELEE_SOURCE_RECORD", mode);
  }
  if (settings.replay_folder.empty() && !settings.replay_month_folders.has_value()) return;
  using host_internal::ReplayDestination;
  const ReplayDestination launch{std::filesystem::u8path(options.replay_dir), options.replay_month_folders};
  ReplayDestination saved{launch.root, settings.replay_month_folders.value_or(launch.monthly)};
  const bool unavailable = !settings.replay_folder.empty() && !gx::replay_folder_available(settings.replay_folder);
  if (!settings.replay_folder.empty() && !unavailable) {
    // An agent copy refuses a saved folder in the player's data folder, as it does --replay-dir.
    host::user_data::require_agent_path(std::filesystem::u8path(settings.replay_folder), "the saved replay folder");
    saved.root = std::filesystem::u8path(settings.replay_folder);
  }
  host_internal::g_replay_saved = saved;
  host_internal::g_replay_default = launch;
  host_internal::g_replay_data_folder = std::filesystem::u8path(settings.settings_path).parent_path() / "Replays";
  host_internal::g_replay_folder_unavailable = unavailable;
  if (unavailable)
    host::log("replay: the saved replay folder %s is unavailable; replays are saved to the default folder %s",
              settings.replay_folder.c_str(), launch.root.u8string().c_str());
  // A replay played back is recorded again into the launch folder, which the app keeps apart from the
  // player's replays (--replay-dir); only a game the player takes over goes to the saved destination
  // (write_replay_recording).
  if (playback) return;
  options.replay_dir = saved.root.u8string();
  options.replay_month_folders = saved.monthly;
}

std::vector<std::string> replay_output_folders() {
  std::vector<std::string> folders;
  const auto add = [&](const std::filesystem::path& folder) {
    const std::string text = folder.u8string();
    if (!text.empty() && std::find(folders.begin(), folders.end(), text) == folders.end()) folders.push_back(text);
  };
  add(std::filesystem::u8path(host::options.replay_dir));
  if (host_internal::g_replay_saved) add(host_internal::g_replay_saved->root);
  if (host_internal::g_replay_default) add(host_internal::g_replay_default->root);
  add(host_internal::g_replay_data_folder);
  return folders;
}

// --replay <file.slp>: play a Slippi replay and record it again (see h_replay_start above).
static std::string g_replay_new_stage;
static std::optional<slippi::content_wire::Stage> g_replay_stage_requirement;
static slippi::NativeReplayStream::FighterPlugins g_replay_plugins;

// Read the metadata after the declared raw event array. A replay event may contain the same
// text bytes as a metadata key.
static nlohmann::json read_replay_footer(const char* path) {
  std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
  constexpr char raw[] = "{U\x03raw[$U#l";
  constexpr char metadata[] = "U\x08metadata";
  uint8_t header[sizeof raw - 1 + 4];
  if (!in.read(reinterpret_cast<char*>(header), sizeof header) ||
      std::memcmp(header, raw, sizeof raw - 1) != 0) return {};
  const auto* len = header + sizeof raw - 1;
  const uint32_t size = (uint32_t(len[0]) << 24) | (uint32_t(len[1]) << 16) | (uint32_t(len[2]) << 8) | len[3];
  // A recording in progress has no raw length or metadata yet. Game Start still identifies
  // recordings that require an installed stage, and those need their metadata to open.
  if (size == 0) return nlohmann::json::object();
  char key[sizeof metadata - 1];
  if (!in.seekg(size, std::ios::cur) || !in.read(key, sizeof key) ||
      std::memcmp(key, metadata, sizeof key) != 0) return {};
  std::vector<uint8_t> data(64 * 1024 + 1);
  in.read(reinterpret_cast<char*>(data.data()), data.size());
  data.resize((size_t)in.gcount());
  if (data.empty() || data.size() > 64 * 1024 || data.back() != '}') return {};
  data.pop_back();   // the closing brace of the replay container
  return nlohmann::json::from_ubjson(data, true, false);
}

static std::string replay_new_stage(const nlohmann::json& json) {
  if (!json.is_object()) return "?";
  if (!json.contains("nucleusStage")) return {};
  const auto& stage = json["nucleusStage"];
  return stage.is_string() && !stage.get_ref<const std::string&>().empty()
      ? stage.get<std::string>() : "?";
}

static std::optional<slippi::NativeReplayStream::FighterPlugins> replay_fighter_plugins(const nlohmann::json& footer) {
  slippi::NativeReplayStream::FighterPlugins plugins;
  if (!footer.contains("nucleusPlugins")) return plugins;
  const auto& object = footer["nucleusPlugins"];
  if (!object.is_object() || object.empty() || object.size() > 4) return {};
  for (auto it = object.begin(); it != object.end(); ++it) {
    const auto& key = it.key();
    const auto& value = it.value();
    if (key.size() != 1 || key[0] < '0' || key[0] > '3' || !value.is_object()) return {};
    for (const char* field : {"name", "file", "sha256"})
      if (!value.contains(field) || !value[field].is_string()) return {};
    const auto name = value["name"].get<std::string>();
    const auto file = value["file"].get<std::string>();
    const auto sha256 = value["sha256"].get<std::string>();
    slippi::content_wire::Sha256 parsed{};
    const auto printable = [](const std::string& text) {
      return !text.empty() && text.size() <= 255 && std::none_of(text.begin(), text.end(), [](unsigned char c) {
        return c < 32 || c == 127;
      });
    };
    if (!printable(name) || !printable(file) || file.find_first_of("/\\:") != std::string::npos ||
        !slippi::content_wire::parse_sha256(sha256, &parsed)) return {};
    plugins.emplace(uint8_t(key[0] - '0'), slippi::NativeReplayStream::FighterPlugin{name, file, slippi::content_wire::hex(parsed)});
  }
  return plugins;
}

std::optional<slippi::content_wire::Stage> replay_stage_requirement(const std::string& metadata, unsigned game_stage) {
  slippi::content_wire::Stage stage;
  const size_t first = metadata.find(' ');
  if (first == std::string::npos) return {};
  size_t digest_at = 0;
  if (game_stage == slippi::kReplayNucleusStage) {
    MuStageBase base{};
    if (mu_content_stage_base(metadata.substr(0, first).c_str(), 0, &base) != MU_CONTENT_OK) return {};
    stage.base = base.kind;
    digest_at = first + 1;
  } else if (game_stage <= UINT8_MAX && first == 64) {
    // Recordings from before the reserved stage ID stored the base in Game Start.
    stage.base = (uint8_t)game_stage;
  }
  const size_t name_at = digest_at + 65;
  MuStageBase base{};
  if (mu_content_stage_base(nullptr, stage.base, &base) != MU_CONTENT_OK ||
      metadata.size() <= name_at || metadata[name_at - 1] != ' ' ||
      !slippi::content_wire::parse_sha256(metadata.substr(digest_at, 64), &stage.content)) return {};
  stage.name = host::mods_menu::drawable(metadata.substr(name_at), 39);
  if (stage.name.empty()) stage.name = "New Stage";
  return stage;
}

// The printable name of the first data-only fighter in the replay's per-port
// "nucleusFighters" metadata, or an empty string for retail and plugin replays.
static std::string replay_added_fighter(const nlohmann::json& footer) {
  if (!footer.contains("nucleusFighters")) return {};
  const auto& named = footer["nucleusFighters"];
  if (!named.is_object() || named.empty()) return "an added fighter";
  for (auto it = named.begin(); it != named.end(); ++it) {
    const auto& key = it.key();
    if (key.size() == 1 && key[0] >= '0' && key[0] <= '3' && g_replay_plugins.count(uint8_t(key[0] - '0'))) continue;
    if (!it.value().is_string()) return "an added fighter";
    const auto& text = it.value().get_ref<const std::string&>();
    const size_t space = text.find(' ');
    std::string name;
    if (space != std::string::npos)
      for (char c : text.substr(space + 1))
        if (c >= 0x20 && c < 0x7F && name.size() < 32) name += c;
    return name.empty() ? "an added fighter" : name;
  }
  return {};
}

// Squad Strike in Direct: the match setup a recording kept ("muSquad", hex of mu_squad_wire.h's
// MU_SQUAD_MATCH_VERSION bytes, NativeReplayStream::set_squad_setup); empty when it has none or it is not
// one this game reads.
std::vector<uint8_t> read_replay_squad_setup(const char* path) {
  std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
  std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  static const char key[] = "U\x07muSquadSU";
  const auto at = std::search(bytes.begin(), bytes.end(), key, key + sizeof key - 1);
  if (at == bytes.end() || bytes.end() - at < (std::ptrdiff_t)sizeof key) return {};
  const size_t length = (uint8_t)*(at + (sizeof key - 1));
  if (length % 2 || bytes.end() - at < (std::ptrdiff_t)(sizeof key + length)) return {};
  std::vector<uint8_t> out;
  auto nibble = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  for (size_t i = 0; i < length; i += 2) {
    const int hi = nibble(*(at + sizeof key + i)), lo = nibble(*(at + sizeof key + i + 1));
    if (hi < 0 || lo < 0) return {};
    out.push_back((uint8_t)(hi << 4 | lo));
  }
  MuSquadSetup setup{};
  if (!mu_squad_match_decode(out.data(), (unsigned)out.size(), &setup)) {
    host::log("replay: %s has a Squad Strike setup this game cannot read; played as a normal match", path);
    return {};
  }
  return out;
}

// A replay must play with the content it was recorded with: different fighter or stage files
// play a different game from the same inputs.
[[noreturn]] static void refuse_replay_before_match(const char* path, const std::string& reason) {
  host::log("replay: %s %s; the match is not started", path, reason.c_str());
  std::fprintf(stderr, "Replay %s.\n", reason.c_str());
  if (!host::g_no_dialogs) {
    const std::string message = "This replay " + reason + ".";
    MessageBoxA(nullptr, message.c_str(), product::kName, MB_ICONINFORMATION | MB_OK);
  }
  host::end_process(host::kReplayRefusedExit);
}

void check_replay_content() {
  if (!g_replay) return;
  if (!g_replay_new_stage.empty()) {
    const auto& stage = g_replay_stage_requirement;
    const auto identity = stage ? slippi::content_wire::from_wire_stage(*stage) : MuStageIdentity{};
    if (!stage || !reserve_match_stage(MU_MATCH_REPLAY, -1, stage->base, &identity)) {
      const std::string why = stage ? "Missing new stage for this replay: " + stage->name +
                                         " (SHA-256 " + slippi::content_wire::hex(stage->content) + ")"
                                    : match_provider_bound() ?
                                        "Replay stage unknown. The stage information is missing or unreadable." :
                                        "This build does not include the stage content required by this replay.";
      host::log("replay: %s; the match is not started", why.c_str());
#ifdef _WIN32
      if (!host::g_no_dialogs) MessageBoxA(nullptr, why.c_str(), PRODUCT_NAME, MB_ICONERROR | MB_OK);
#endif
      drop_replay_recording();
      host::request_exit(host::kReplayRefusedExit);
      return;
    }
  }
}

bool host_internal::replay_uses_installed_roster() { return !g_replay_plugins.empty(); }

bool host_internal::replay_plugins_match() {
  for (const auto& [port, required] : g_replay_plugins) {
    const uint8_t* player = g_replay_start.game_info + 0x60 + 0x24 * port;
    const auto actual = roster_plugin(player[0]);
    if (player[1] != 3 && actual.name == required.name && actual.file == required.file &&
        actual.sha256 == required.sha256) continue;
    const std::string why = "Missing fighter for this replay: " + required.name + " (" + required.file +
        ", SHA-256 " + required.sha256 + "). Install and approve the same fighter and plugin.";
    host::log("replay: %s The match is not started.", why.c_str());
    if (!host::g_no_dialogs) MessageBoxA(nullptr, why.c_str(), product::kName, MB_ICONERROR | MB_OK);
    return false;
  }
  return true;
}

bool set_replay(const char* path) {
  const auto footer = read_replay_footer(path);
  g_replay_new_stage = replay_new_stage(footer);
  const auto plugins = replay_fighter_plugins(footer);
  if (!plugins) refuse_replay_before_match(path, "has unreadable fighter plugin information");
  g_replay_plugins = *plugins;
  const auto added_fighter = replay_added_fighter(footer);
  // The recording's local IDs cannot bind its data-only fighters on playback.
  if (!added_fighter.empty())
    refuse_replay_before_match(path, "was recorded with an added fighter (" + added_fighter +
                                    "). Playback with added fighters is unavailable");
  const auto recorded_word = [&footer](const char* key) -> uint32_t {
    const auto entry = footer.find(key);
    return entry != footer.end() && entry->is_number_integer() ? entry->get<uint32_t>() : 0u;
  };
  g_replay_feature_options2 = recorded_word("muOptions2");
  g_replay_feature_options3 = recorded_word("muOptions3");
  g_replay_cpu_ai = recorded_word("muCpuAi") & 0xFFFFu;
  // Any archive layer or gameplay option we cannot apply can change a match
  // even when its fighter and stage IDs match retail.
  constexpr uint32_t options2 = MU_GAME_OPTION2_20XX_CPUS | MU_GAME_OPTION2_STADIUM_FROZEN;
  constexpr uint32_t options3 = MU_GAME_OPTION3_CPU_ALL | MU_GAME_OPTION3_LOCKED_CONTENT |
                                MU_GAME_OPTION3_SKIP_RESULTS;
  if (footer.contains("modProfile") || recorded_word("muOptions") ||
      (g_replay_feature_options2 & ~options2) || (g_replay_feature_options3 & ~options3))
    refuse_replay_before_match(path, "needs content this version does not support");
  bool squads = false;
  g_replay_squad_setup = read_replay_squad_setup(path);   // Squad Strike in Direct ("muSquad"), else empty
  squads = !g_replay_squad_setup.empty();
  if (squads) host::log("replay: Squad Strike in Direct, played with its recorded setup (%zu bytes)", g_replay_squad_setup.size());
  if (host::gameplay::vanilla_only() &&
      (g_replay_feature_options2 ||
       (g_replay_feature_options3 & MU_GAME_OPTION3_CPU_ALL) || g_replay_cpu_ai || squads)) {
    std::fprintf(stderr, "--vanilla-only cannot play a replay recorded with gameplay mods; open it in a normal launch\n");
    return false;
  }
  last_logged_defense.fill(-1);
  g_replaying = true;
  if (g_replay_cpu_ai) host::log("replay: recorded with CPU AI choices %04X", g_replay_cpu_ai);
  g_replay = Slippi::SlippiGame::FromFile(path);
  replay_coach::clear();
  if (!g_replay || !g_replay->AreSettingsLoaded()) {
    host::log("replay: cannot read %s", path);
    g_replay.reset();
    return false;
  }
  g_replay_path = path;
  g_replay_game_start = read_replay_event(path, 0x36);
  {
    // The coach's tips from the file itself, before anything plays (host/replay_scan.h).
    const double started = host::now_seconds();
    const std::vector<replay_coach::Event> found = replay_scan::scan(*g_replay);
    replay_coach::add_scanned(found);
    host::log("replay: %zu frame data events read from the file (%.0f ms)", found.size(), (host::now_seconds() - started) * 1000.0);
    if (host::test_env::getenv("MELEE_TEST_COACH_LOG")) {   // tests: the file's readings, to compare with the game's
      for (const replay_coach::Event& e : found) {
        if (e.kind != replay_coach::Kind::Shield && e.kind != replay_coach::Kind::Hit) continue;
        const replay_coach::Readout r = replay_coach::readout(e);
        host::log("scan: frame %d P%d %s %s %s (move %d)", e.frame, e.actor + 1, r.head.c_str(), r.value.c_str(), r.detail.c_str(), e.move);
      }
    }
  }
  g_replay_game_end = read_replay_event(path, 0x39);
  if (g_replay_game_start.empty()) { host::log("replay: %s has no Game Start event", path); g_replay.reset(); return false; }
  Slippi::GameSettings* s = g_replay->GetSettings();
  g_replay_stream.set_event_sink(nullptr);   // the viewer's own recording is not broadcast
  if (s->stage == slippi::kReplayNucleusStage && g_replay_new_stage.empty()) g_replay_new_stage = "?";
  g_replay_stage_requirement = replay_stage_requirement(g_replay_new_stage, s->stage);
  if (const auto& stage = g_replay_stage_requirement) {
    s->stage = stage->base;
    s->header[3] = (s->header[3] & 0xFFFF0000u) | stage->base;
    MuStageBase base{};
    mu_content_stage_base(nullptr, stage->base, &base);
    g_replay_stream.set_nucleus_stage(std::string(base.path) + " " +
                                      slippi::content_wire::hex(stage->content) + " " + stage->name);
  } else {
    g_replay_stream.set_nucleus_stage({});
  }
  replay_control::forget_takeovers();
  if (!g_replay_stream.begin(g_replay_game_start, s->geckoCodes)) {
    host::log("replay: cannot start recording: %s", g_replay_stream.error().c_str());
    g_replay.reset();
    return false;
  }
  g_replay_written = false;
  g_replay_stream.set_fighter_plugins(g_replay_plugins);
  g_replay_stream.set_squad_setup(g_replay_squad_setup);   // the viewer's recording plays back the same way
  std::array<uint32_t, Slippi::GAME_INFO_HEADER_SIZE> header = s->header;
  // Dolphin's prepareGameInfo: a player who is Sheik or Zelda gets that character in the header.
  for (int i = 0; i < 4; ++i) {
    if (!g_replay->DoesPlayerExist((int8_t)i)) continue;
    const uint8_t ext = s->players[(uint8_t)i].characterId;
    if (ext != 0x12 && ext != 0x13) continue;
    header[24 + 9 * i] = (header[24 + 9 * i] & 0x00FFFFFFu) | (uint32_t)ext << 24;
  }
  for (int i = 0; i < Slippi::GAME_INFO_HEADER_SIZE; ++i)
    for (int b = 0; b < 4; ++b) g_replay_start.game_info[4 * i + b] = (uint8_t)(header[i] >> (24 - 8 * b));
  g_replay_start.random_seed = s->randomSeed;
  g_replay_start.is_pal = s->isPAL;
  auto version = g_replay->GetVersion();
  g_replay_start.preload_ps = version[0] > 1 || (version[0] == 1 && version[1] > 2);
  g_replay_start.frozen_ps = s->isFrozenPS;
  g_replay_start.resync = host::test_env::getenv("MELEE_REPLAY_RESYNC") != nullptr;   // Legacy plays without resync too
  g_replay_start.codes = replay_codes(*s, &g_replay_start.ps_frozen_toggle);
  // Which fighter each port's inputs were for: the game refuses the replay when the character the
  // block names makes another fighter here (recorded with other installed fighters, mu_match_check.c).
  for (int i = 0; i < 4; ++i) g_replay_start.first_kind[i] = 0xFF;
  if (g_replay->DoesFrameExist(Slippi::GAME_FIRST_FRAME)) {
    const Slippi::FrameData* first = g_replay->GetFrame(Slippi::GAME_FIRST_FRAME);
    for (uint8_t port = 0; port < 4; ++port) {
      const auto it = first->players.find(port);
      if (it != first->players.end() && it->second.hasPost) g_replay_start.first_kind[port] = it->second.internalCharacterId;
    }
  }
  // External IDs above the retail VS roster can also name a modded
  // character even when the first frame has the same internal ID.
  for (uint8_t port = 0; port < 4; ++port) {
    const uint8_t* player = g_replay_start.game_info + 0x60 + 0x24 * port;
    if (player[1] != 3 && player[0] >= kRetailPlayableFighters &&
        player[0] < 33 && !g_replay_plugins.count(port))
      refuse_replay_before_match(path, "needs content this version does not support");
  }
  host::log("replay: %s, Slippi %s, frames %d..%d, stage %u, seed %08X, frozen PS %u (code toggle %u)%s",
            path, g_replay->GetVersionString().c_str(), Slippi::GAME_FIRST_FRAME, g_replay->GetLatestIndex(),
            (unsigned)s->stage, s->randomSeed, (unsigned)s->isFrozenPS, (unsigned)g_replay_start.ps_frozen_toggle,
            g_replay_start.resync ? ", resync on" : "");
  // The viewer's controls: this engine can keep states of the game and return to them.
  replay_control::Engine engine;
  engine.keep = replay_keep;
  engine.restore = replay_restore;
  engine.oldest_kept = [] {
    return g_replay_marks.empty() ? replay_control::kNoFrame : g_replay_marks.begin()->first;
  };
  if (!g_replay->IsProcessingComplete()) {
    engine.live_range = [] {
      const int32_t last = g_replay->GetLatestPlayableIndex();
      return replay_control::LiveRange{last, g_replay->IsProcessingComplete()};
    };
  }
  {
    // The players, for the takeover menu: "P1 Falco".
    static const char* const kNames[26] = {"Captain Falcon", "Donkey Kong", "Fox", "Mr. Game & Watch", "Kirby", "Bowser",
        "Link", "Luigi", "Mario", "Marth", "Mewtwo", "Ness", "Peach", "Pikachu", "Ice Climbers", "Jigglypuff", "Samus",
        "Yoshi", "Zelda", "Sheik", "Falco", "Young Link", "Dr. Mario", "Roy", "Pichu", "Ganondorf"};
    std::string names[4];
    uint32_t ports = 0;
    for (int i = 0; i < 4; ++i) {
      if (!g_replay->DoesPlayerExist((int8_t)i)) continue;
      ports |= 1u << i;
      const uint8_t c = s->players[(uint8_t)i].characterId;
      names[i] = "P" + std::to_string(i + 1) + " " + (c < 26 ? kNames[c] : "Fighter");
    }
    replay_control::set_players(ports, names);
  }
  replay_control::set_replay_path(path);
  if (!replay_control::validate_launch_range(Slippi::GAME_FIRST_FRAME, g_replay->GetLatestIndex(),
                                             g_replay->IsProcessingComplete())) {
    host::request_exit(2);
    return false;
  }
  replay_control::begin(Slippi::GAME_FIRST_FRAME, g_replay->GetLatestIndex(), engine);
  host::set_replay_viewing(true);
  return true;
}

}  // namespace source_port
