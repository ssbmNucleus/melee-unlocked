"""Every kind of crash leaves melee_port_crash.txt with a call stack, a minidump and the lines in the log,
and what is not a crash leaves the game playing.

    python port/tests/crash_report_test.py <path to melee_source.exe>

Needs the player's own disc (MELEE_TEST_ISO) and the game library: melee_game.dll beside the program,
or MELEE_GAME_DLL naming one. Without either it says so and exits 77, which ctest counts as skipped,
as it does for a public build (--print-info says public_build: it has no test switches). A build
that is not public and does not arm the test crash fails.

Each case is a hidden run with MELEE_TEST_CRASH (app/crash_report.cpp) and one MELEE_TEST_CRASH_KIND,
in a scratch folder of its own: its working directory (where the crash files go), its own user
folder and settings file, MELEE_AGENT_COPY=1. 0.1.1 closed on 0xC0000005 with no report at all as a
match loaded (Unlocked issue 28); these are the faults that could do that: a stack overflow on the
game's thread or on another (a thread out of stack cannot write a report), a fault in the game's own
code (a bad call from it, or one of its own instructions), and another library taking the
unhandled-exception filter. That last one is accepted without a report, but the log must name the
library. The access violations on the game's thread and on another, and an unhandled C++ exception,
are the ordinary cases. Each crash must end on its own with the fault's code, without a window, and
leave a report that names the thread and has the stack lines. guard-page is not a crash: a guard page
exception in the game library's code, handled further up, must leave the game playing to its end.
A bad call from the game (game-call through 0x10, game-call-null through a null pointer, in the opening
menus and in a match) stops where there is no code: the report must say so and walk the stack from the
call's caller, whose line is the first and is in the game library (Unlocked issue 63: a null call had no
stack lines at all).

die-crash is a fatal error (host::die) and, while its report is being written, a crash on another
thread: the first one owns the report and the exit (70), so there is no CRASH line anywhere.

Two more cases crash in a match: the scripted VS match the match digest plays, recorded, with a fault
in the game library's code after it has started. In the first the replay save is as slow as the
slowest players saw (8.5 s): the match's replay must be saved, whole, beside the report; it is saved
right after the report's text and before the minidump, with a limit of its own. In the second the
file's close hangs for 60 s (antivirus checking it as it closes), past that limit: the whole replay
must still have its real name, as it is named before it is closed, the log must say it is saved (never
"not saved"), and a reader that opens it while the game still holds it open (as Node's and Rust's opens
share it on Windows) must read it whole.

Linux (port/linux/full/crash_linux.inl) has signal handlers instead of the unhandled-exception filter,
and the same kinds with its own expectations (LINUX_CASES): a crash ends the process on its signal
(SIGSEGV for all of these) and leaves melee_port_crash.txt naming the signal, with its stack lines and
no minidump or thread line. A stack overflow on any thread leaves one (every thread has a stack for
signals), a bad call from the game's code is the game's fault as on Windows (its "game crash" lines,
and the report walks the stack from the caller), and the crashed match's replay is saved after the
report's text, not before it. The two kinds that exist only on Windows say so and pass: the game says
it of guard-page and plays on; replaced (another library taking the unhandled-exception filter) has
nothing to take on Linux and is not run. die-crash runs there a second time with its dialog up for 15 s (a
stand-in the player answers then, MELEE_TEST_DIALOG_DELAY_MS): the game must wait for it and still exit
with 70, as Windows does, not end on the waiting crash's 10 s alarm. Three more cases crash in the match there: a bad call from the
game through a null pointer, whose replay must be saved and whose report must still walk from the
caller; the same from a stack damaged further up (walk-fault), whose walk from the caller faults and
must end there, with the rest of the report, the log's lines and the replay still to follow; and a
fault in the game's code whose save hangs for 60 s, which must leave the report, no partial replay,
the log's line that the replay was not saved within 15 s, and a process that ended within that limit
of the report's text. The empty Game_*.slp.part that hung save leaves, dated 11 minutes back, must be gone
after the next start; a fresh empty one (a save under way in another client) and a .part with bytes in it
must stay. The game needs a display there (DISPLAY or WAYLAND_DISPLAY);
without one the gate skips. Other systems skip."""
import json
import os
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "tools"))
from agent_launch import COVERAGE_TIMEOUT_FACTOR, launch_agent  # noqa: E402
from game_launch import fresh_env, require_disc, shared_sysgen_dir, watch_client  # noqa: E402
from print_info_test import CRASH_FILES, visible_windows  # noqa: E402

LIMIT = 90.0
SKIP = 77
FRAME = 150    # past the boot, in the opening menus
FRAMES = 600   # the run's end, for the kinds that are not a crash
ACCESS, OVERFLOW, DIED, CLEAN = 0xC0000005, 0xC00000FD, 70, 0   # 70: host::die (kDieExit)
GAME_THREAD, OTHER_THREAD = "(the game's own thread)", "(not the game's thread)"

# The crash in a match: a seeded Battlefield match booted directly (--boot-match skips the opening
# menus), recorded, with the fault some 270 match frames in. The replay is written to the working
# directory, beside the report, as slowly as the slowest save players saw.
IN_MATCH = {
    "name": "game-code in a match",
    "folder": "in-match",
    "frame": 270,
    "frames": 600,
    "limit": 240.0,
    "args": ["--boot-match", "--record-native", "--rng-seed", "0x12345678", "--match", "31:11:13"],
    "match_script": True,
    "env": {"MELEE_TEST_REPLAY_WRITE_DELAY_MS": "8500"},
    "replay": True,
}
# The same with the replay file's close hung for 60 s, past the save's 15 s limit: "late_close", the file's
# time is its close's (Windows sets it then), which comes when the process ends. "reader": while the game
# runs, a reader opens the named replay and reads it (reader_probe).
CLOSE_HUNG = dict(IN_MATCH, name="game-code in a match, close hung 60 s", folder="in-match-close",
                  env={"MELEE_TEST_REPLAY_CLOSE_DELAY_MS": "60000"}, late_close=True, reader=True)
SAVED_CLOSING = ["log:crash report: the match's replay is saved (", "!log:the match's replay was not saved"]
DIE_CRASH_HEAD = "FATAL: test: a fatal error, then a crash on another thread while its report is written"
# A bad call (no code at the fault, null too): the report's note, then the stack from the caller in the game.
NO_CODE = "report:no code at the fault (a call through a bad pointer)"

# kind, exit code, first line of the report (None: there must be no report), the thread line, what else
# the report or the log must hold ("!report:", "!log:": must not hold), and (optionally) how the run differs
# from the opening-menus one.
CASES = [
    ("", ACCESS, "CRASH: exception C0000005", OTHER_THREAD, []),
    ("game", ACCESS, "CRASH: exception C0000005", GAME_THREAD, ["report:stack ", "report:melee_game.dll+0x"]),
    ("overflow", OVERFLOW, "CRASH: exception C00000FD", GAME_THREAD,
     ["report:frames not shown", "report:melee_game.dll+0x"]),
    ("worker-overflow", OVERFLOW, "CRASH: exception C00000FD", OTHER_THREAD, ["report:frames not shown"]),
    ("game-call", ACCESS, "CRASH: exception C0000005", GAME_THREAD,
     [NO_CODE, "report:stack  0: melee_game.dll+0x", "log:game crash C0000005 calling 0000000000000010"]),
    ("game-call-null", ACCESS, "CRASH: exception C0000005", GAME_THREAD,
     [NO_CODE, "report:stack  0: melee_game.dll+0x", "log:game crash C0000005 calling 0000000000000000"]),
    ("game-code", ACCESS, "CRASH: exception C0000005", GAME_THREAD,
     ["report:(melee_game.dll+0x", "report:stack  0: melee_game.dll+0x", "log:game crash C0000005 at melee_game.dll+0x"]),
    ("replaced", ACCESS, None, None,
     ["log:crash report: the unhandled-exception filter is now melee_source.exe+0x"]),
    ("guard-page", CLEAN, None, None,
     ["log:test: a guard page exception inside the game library was handled; the game carries on"]),
    ("throw", DIED, "FATAL: the game stopped on an internal error: test exception text", None, []),
    ("die-crash", DIED, DIE_CRASH_HEAD, None, ["!report:CRASH:", "!log:CRASH:"]),
    ("game-code", ACCESS, "CRASH: exception C0000005", GAME_THREAD,
     ["report:(melee_game.dll+0x", "log:game crash C0000005 at melee_game.dll+0x", "log:replay: recording written to"],
     IN_MATCH),
    ("game-code", ACCESS, "CRASH: exception C0000005", GAME_THREAD,
     ["report:(melee_game.dll+0x", "log:game crash C0000005 at melee_game.dll+0x", *SAVED_CLOSING], CLOSE_HUNG),
    # A bad call from the game in the match, through a null pointer: the replay is saved, and the report
    # walks the stack from the caller.
    ("game-call-null", ACCESS, "CRASH: exception C0000005", GAME_THREAD,
     [NO_CODE, "report:stack  0: melee_game.dll+0x", "log:game crash C0000005 calling 0000000000000000",
      "log:replay: recording written to"],
     dict(IN_MATCH, name="game-call-null in a match", folder="in-match-null", env={})),
]
# Linux: the same kinds in the same order, but the null call in a match only and die-crash a second time (its
# dialog up 15 s), then two more in a match: walk-fault and a hung save. The exit is the signal the process
# ended on, as run() reports it; WINDOWS_KIND marks the kind that is not run there. Options as above, "stacks":
# the fewest stack lines, and "hung": the replay's save never ends (hung_problems, next_start_problems).
SEGV = -signal.SIGSEGV & 0xFFFFFFFF
SEGV_HEAD = "CRASH: signal 11 (Segmentation fault)"
WINDOWS_KIND = "windows"
REPLAY_LIMIT = 15.0   # s: the crash report's limit for the replay's save (kReplayLimit, kReplayLimitMs)
LINUX_CASES = [
    ("", SEGV, SEGV_HEAD, None, []),
    ("game", SEGV, SEGV_HEAD, None, ["report:melee_game.so+0x"]),
    ("overflow", SEGV, SEGV_HEAD, None, []),
    ("worker-overflow", SEGV, SEGV_HEAD, None, []),
    ("game-call", SEGV, SEGV_HEAD, None,
     [NO_CODE, "report:stack  0: melee_game.so+0x", "log:game crash signal 11 calling 0000000000000010"]),
    ("game-code", SEGV, SEGV_HEAD, None,
     ["report:(melee_game.so+0x", "report:: melee_game.so+0x", "log:game crash signal 11 at melee_game.so+0x"]),
    ("replaced", WINDOWS_KIND, "another library taking the unhandled-exception filter: Linux has none to take", None, []),
    ("guard-page", CLEAN, None, None, ["log:test: guard-page is a Windows kind"]),
    ("throw", DIED, "FATAL: the game stopped on an internal error: test exception text", None, []),
    ("die-crash", DIED, DIE_CRASH_HEAD, None, ["!report:CRASH:", "!log:CRASH:"]),
    # The same with its dialog up for 15 s, past the waiting crash's old 10 s alarm: still 70. The fatal error
    # is on a thread of its own and the game plays on behind its dialog, so the run's end is put past the
    # dialog's (FRAMES would end it with 0 about 12 s in).
    ("die-crash", DIED, DIE_CRASH_HEAD, None, ["!report:CRASH:", "!log:CRASH:"],
     {"name": "die-crash, dialog up 15 s", "folder": "die-crash-dialog", "env": {"MELEE_TEST_DIALOG_DELAY_MS": "15000"},
      "frames": 2500, "least": 15.0}),
    ("game-code", SEGV, SEGV_HEAD, None,
     ["report:(melee_game.so+0x", "log:game crash signal 11 at melee_game.so+0x", "log:replay: recording written to"],
     IN_MATCH),
    ("game-code", SEGV, SEGV_HEAD, None,
     ["report:(melee_game.so+0x", "log:game crash signal 11 at melee_game.so+0x", *SAVED_CLOSING], CLOSE_HUNG),
    # A bad call from the game in the match, through a null pointer: the match's replay is saved, and the
    # report walks the stack from the caller.
    ("game-call-null", SEGV, SEGV_HEAD, None,
     [NO_CODE, "report:stack  0: melee_game.so+0x", "log:game crash signal 11 calling 0000000000000000",
      "log:replay: recording written to"],
     dict(IN_MATCH, name="game-call-null in a match", folder="in-match-null", env={})),
    # The same from a stack damaged above the caller: the walk faults and ends there, and the report, the
    # log's lines and the replay still follow.
    ("walk-fault", SEGV, SEGV_HEAD, None,
     [NO_CODE, "report:stack  0: melee_game.so+0x", "report:the walk from the caller stopped at a fault",
      "log:game crash signal 11 calling 0000000000000000", "log:replay: recording written to"],
     dict(IN_MATCH, name="walk-fault in a match", folder="in-match-walk", env={}, stacks=1)),
    # A save that hangs: the report is not held up by it, and no partial replay is left.
    ("game-code", SEGV, SEGV_HEAD, None,
     ["report:(melee_game.so+0x", "log:game crash signal 11 at melee_game.so+0x",
      f"log:crash report: the match's replay was not saved within {REPLAY_LIMIT:.0f} s; the report did not wait for it"],
     dict(IN_MATCH, name="game-code in a match, save hung 60 s", folder="in-match-hung",
          env={"MELEE_TEST_REPLAY_WRITE_DELAY_MS": "60000"}, replay=False, hung=True)),
]
SLP_HEAD = b"{U\x03raw[$U#l"   # how every .slp file starts


def replay_problems(folder, linux=False, late_close=False):
    """What is wrong with the replay the crashed match must have left in its working directory, saved
    before the minidump was (Linux, which has none: after the report's text was). late_close: the file
    was still open as the process ended, so Windows gave it that time."""
    replays = sorted(folder.glob("Game_*.slp"))
    if not replays:
        parts = sorted(f"{p.name} ({p.stat().st_size} bytes)" for p in folder.glob("Game_*.part"))
        return ["no Game_*.slp replay beside the report" + (f" (left as {parts})" if parts else "")]
    replay = max(replays, key=lambda p: p.stat().st_size)
    data = replay.read_bytes()
    if len(data) < 4096 or not data.startswith(SLP_HEAD):
        return [f"the replay is not whole ({len(data)} bytes, starts {data[:12]!r})"]
    dump, text = folder / CRASH_FILES[1], folder / CRASH_FILES[0]
    if not late_close and dump.is_file() and replay.stat().st_mtime_ns > dump.stat().st_mtime_ns:
        return ["the replay was written after the minidump"]
    if linux and text.is_file() and text.stat().st_mtime_ns > replay.stat().st_mtime_ns:
        return ["the report's text was written after the replay"]
    parts = sorted(p.name for p in folder.glob("Game_*.part"))
    if parts:
        return [f"the replay's temporary file is left: {parts}"]
    return []


def hung_problems(folder, ended):
    """What is wrong after a crash whose replay save never ends: it may leave no Game_*.slp at all (the
    save writes under a temporary name), and the process must end within the save's limit of the report's
    text (the text is written at the crash, then the save is waited for at most REPLAY_LIMIT)."""
    problems = [f"a partial replay is left: {p.name} ({p.stat().st_size} bytes)" for p in sorted(folder.glob("Game_*.slp"))]
    text = folder / CRASH_FILES[0]
    if text.is_file():
        after = ended - text.stat().st_mtime
        if after > REPLAY_LIMIT + 5:
            problems.append(f"the process ended {after:.1f} s after the report's text (the save's limit is "
                            f"{REPLAY_LIMIT:.0f} s)")
    return problems


def next_start_problems(exe, iso, extra, env, folder):
    """The game started again on the folder a hung save left its empty Game_*.slp.part in, dated back 11
    minutes as if that start came later: that one must go (remove_unfinished_replay_parts,
    app/replay_args.cpp, which takes only ones over 10 minutes old). A fresh empty one, as another
    client's save under way has, must stay, and so must an old one with bytes in it, as a whole replay
    that could not be named is left. An old one with bytes whose replay was saved in full (a finished
    .slp of the same time with the same bytes: a save that went on to another folder) must go, and
    never the finished .slp. The same holds in a month folder (2000-01), but only the writer's folders
    are looked at, and no link is followed or taken for a finished copy: a .part in another folder in
    it, one whose finished name is a hard link to the .part itself or a symbolic link to it, and one
    whose only finished copy is behind a month folder that is a link (a junction on Windows) to a
    folder outside must all stay, and the folder outside untouched."""
    empty = [p for p in folder.glob("Game_*.slp.part") if p.stat().st_size == 0]
    if not empty:
        return ["the hung save left no empty Game_*.slp.part for the next start to remove"]
    old = time.time() - 11 * 60
    for p in empty:
        os.utime(p, (old, old))
    kept = folder / "Game_20000101T000000.slp.part"
    kept.write_bytes(SLP_HEAD + bytes(64))
    fresh = folder / "Game_20000101T000001.slp.part"
    fresh.write_bytes(b"")
    doubled, saved = folder / "Game_20000101T000002.slp.part", folder / "Game_20000101T000002.slp"
    for p in (doubled, saved):
        p.write_bytes(SLP_HEAD + bytes(80))
    other, other_saved = folder / "Game_20000101T000003.slp.part", folder / "Game_20000101T000003_1.slp"
    other.write_bytes(SLP_HEAD + bytes(72))
    other_saved.write_bytes(SLP_HEAD + bytes(71) + b"\x01")   # same time, other bytes: another replay
    def replay(path, size):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(SLP_HEAD + bytes(size))
        return path
    # In a month folder: goes. In another folder in it: stays, as the writer never saves there.
    monthly, monthly_saved = replay(folder / "2000-01" / "Game_20000101T000004.slp.part", 90), \
        replay(folder / "Game_20000101T000004.slp", 90)
    elsewhere, elsewhere_saved = replay(folder / "Other Project" / "Game_20000101T000005.slp.part", 91), \
        replay(folder / "Game_20000101T000005.slp", 91)
    # The finished name is the .part itself: a hard link to it, or a symbolic link (where one can be made).
    hard = replay(folder / "Game_20000101T000006.slp.part", 92)
    os.link(hard, folder / "Game_20000101T000006.slp")
    soft = replay(folder / "Game_20000101T000007.slp.part", 93)
    try:
        os.symlink(soft, folder / "Game_20000101T000007.slp")
    except OSError:   # Windows without the right to make symbolic links
        pass
    # A month folder that is a link to a folder outside: neither followed nor touched.
    outside = folder.parent / f"{folder.name}-outside"
    outside_part, outside_saved = replay(outside / "Game_20000101T000008.slp.part", 94), \
        replay(outside / "Game_20000101T000009.slp", 95)
    behind = replay(folder / "Game_20000101T000009.slp.part", 95)
    linked = folder / "2000-02"
    if os.name == "nt":
        import _winapi
        _winapi.CreateJunction(str(outside), str(linked))
    else:
        os.symlink(outside, linked, target_is_directory=True)
    for p in (kept, doubled, other, monthly, elsewhere, hard, soft, outside_part, behind):
        os.utime(p, (old, old))
    code, alive, windows, took, _ = run(exe, iso, extra, env, folder, log_name="next-start.log")
    problems = []
    if alive or code != CLEAN:
        problems.append(f"the next start {'was still running' if alive else 'ended with ' + exit_text(code)}")
    if windows:
        problems.append(f"the next start showed a window {windows}")
    left = [p.name for p in empty if p.exists()]
    if left:
        problems.append(f"the next start left the empty {left}")
    if not kept.exists():
        problems.append("the next start removed a Game_*.slp.part with bytes in it")
    if not fresh.exists():
        problems.append("the next start removed a fresh empty Game_*.slp.part (a save under way elsewhere)")
    if doubled.exists():
        problems.append("the next start left a Game_*.slp.part whose replay was saved in full")
    if not other.exists():
        problems.append("the next start removed a Game_*.slp.part whose bytes no finished replay holds")
    if monthly.exists():
        problems.append("the next start left a Game_*.slp.part in a month folder whose replay was saved in full")
    stayed = {"in another folder in the replay folder": elsewhere, "whose finished name is a hard link to it": hard,
              "whose finished name is a symbolic link to it": soft, "in a folder outside, behind a link": outside_part,
              "whose only finished copy is behind a link": behind}
    for why, p in stayed.items():
        if not p.exists():
            problems.append(f"the next start removed a Game_*.slp.part {why}")
    gone = [p.name for p in (saved, other_saved, monthly_saved, elsewhere_saved, outside_saved) if not p.exists()]
    if gone:
        problems.append(f"the next start removed a finished replay: {gone}")
    if os.name == "nt":
        os.rmdir(linked)   # the junction only
    else:
        linked.unlink()
    return problems


def read_shared(path):
    """The file's bytes, opened as Node's and Rust's opens do on Windows (sharing reading, writing
    and deleting with the game's own handle), or None when it cannot be opened. Elsewhere a plain read."""
    if os.name != "nt":
        try:
            return path.read_bytes()
        except OSError:
            return None
    import ctypes
    from ctypes import wintypes
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD,
                                wintypes.DWORD, wintypes.HANDLE]
    k32.CreateFileW.restype = wintypes.HANDLE
    k32.ReadFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
                             ctypes.c_void_p]
    k32.CloseHandle.argtypes = [wintypes.HANDLE]
    GENERIC_READ, SHARE_ALL, OPEN_EXISTING = 0x80000000, 7, 3
    handle = k32.CreateFileW(str(path), GENERIC_READ, SHARE_ALL, None, OPEN_EXISTING, 0x80, None)
    if handle in (None, wintypes.HANDLE(-1).value):
        return None
    try:
        out, chunk, got = bytearray(), ctypes.create_string_buffer(1 << 16), wintypes.DWORD(0)
        while k32.ReadFile(handle, chunk, len(chunk), ctypes.byref(got), None) and got.value:
            out += chunk.raw[:got.value]
        return bytes(out)
    finally:
        k32.CloseHandle(handle)


def reader_probe(folder, seen):
    """While the game runs: once the replay has its real name, a reader opens it and reads it (read_shared).
    The first whole read goes into seen."""
    def probe():
        if "bytes" in seen:
            return
        for p in folder.glob("Game_*.slp"):
            data = read_shared(p)
            if data is not None:
                seen["bytes"], seen["name"] = data, p.name
                return
            seen["refused"] = p.name
    return probe


def reader_problems(folder, seen):
    """What is wrong with what the reader read while the game still held the named replay open."""
    if "bytes" not in seen:
        return [f"no reader could open the named replay while the game held it ({seen.get('refused', 'never named')})"]
    final = folder / seen["name"]
    if not final.is_file() or seen["bytes"] != final.read_bytes():
        return [f"the reader read {len(seen['bytes'])} bytes of {seen['name']} while it was open, not the whole replay"]
    return []


def exit_text(code):
    """An exit as a person reads it: a code, or (Linux) the signal the process ended on."""
    if os.name != "nt" and code >= 0x80000000:
        number = 0x100000000 - code
        try:
            return f"signal {number} ({signal.Signals(number).name})"
        except ValueError:
            return f"signal {number}"
    return f"{code:#x}"


def run(exe, iso, extra, env, folder, limit=LIMIT, probe=None, log_name="melee_port.log"):
    started = time.monotonic()
    with launch_agent(exe, iso, folder, timeout=limit, cwd=folder, env=env, extra=extra,
                      user_dir="User", settings_path="settings.ini", log_name=log_name) as game:
        code, alive, windows, took, ended = watch_client(game, visible_windows, probe, started)
    return code & 0xFFFFFFFF, alive, windows, took, ended


def public_build(exe, env, cwd):
    """--print-info's public_build (True, False), or None when it cannot be read."""
    try:
        out = subprocess.run([str(exe), "--print-info"], stdin=subprocess.DEVNULL, capture_output=True, text=True,
                             errors="replace", cwd=str(cwd), env=env, timeout=60 * COVERAGE_TIMEOUT_FACTOR).stdout
        line = next(l for l in out.splitlines() if l.strip().startswith("{"))
        return bool(json.loads(line)["public_build"])
    except (subprocess.TimeoutExpired, StopIteration, ValueError, KeyError):
        return None


def check(exe):
    found = require_disc(exe)
    if not found:
        return SKIP
    linux = sys.platform.startswith("linux")
    if os.name != "nt" and not linux:
        print("skipped: the crash kinds are checked on Windows and Linux")
        return SKIP
    if linux and not (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")):
        print("skipped: no display (DISPLAY or WAYLAND_DISPLAY): the game needs one to start")
        return SKIP
    exe, iso, dll = found
    sys_dir = HERE.parent / "slippi_sys"
    base_env = fresh_env(MELEE_GAME_DLL=str(dll.resolve()),
                         MELEE_AGENT_COPY="1",        # never the player's Slippi account, whoever runs this
                         MELEE_NO_GC_ADAPTER="1")     # never take the adapter from a game the player is running
    failures = []
    with tempfile.TemporaryDirectory(prefix="mu_crash_report_") as scratch:
        scratch = Path(scratch)
        public = public_build(exe, base_env, scratch)
        if public:
            print("skipped: a public build has no MELEE_TEST_CRASH (--print-info says public_build)")
            return SKIP
        match_script = scratch / "match_only.txt"
        match_body = (HERE / "fixtures" / "digest_vs.txt").read_text(encoding="ascii").split("@match\n", 1)[1]
        match_script.write_text(match_body, encoding="ascii")
        for kind, code_wanted, head, thread, more, *options in (LINUX_CASES if linux else CASES):
            setup = options[0] if options else {}
            name = setup.get("name", kind or "access violation")
            if code_wanted == WINDOWS_KIND:
                print(f"ok   {name}: a Windows kind ({head}), not run")
                continue
            folder = scratch / setup.get("folder", kind or "worker")
            folder.mkdir()
            log = folder / "melee_port.log"
            settings = folder / "settings.ini"
            settings.write_text("discordon 0\n", encoding="ascii")
            env = dict(base_env, MELEE_TEST_CRASH=str(setup.get("frame", FRAME)), **setup.get("env", {}))
            if kind:
                env["MELEE_TEST_CRASH_KIND"] = kind
            replays = folder if setup.get("replay") or setup.get("hung") else folder / "Replays"
            sysgen = shared_sysgen_dir(folder / "sysgen")
            timed = setup.get("replay") or setup.get("least") or kind in ("replaced", "die-crash")
            pace = [] if timed else ["--fast"]
            common = [*pace, "--sys-dir", str(sys_dir), "--sysgen-data-dir", str(sysgen),
                      "--card-dir", str(folder / "Card"), "--replay-dir", str(replays), "--fighters-dir", "none"]
            extra_args = [a for a in setup.get("args", []) if a not in pace]
            if setup.get("match_script"):
                extra_args += ["--script", str(match_script)]
            extra = [*common, "--frames", str(setup.get("frames", FRAMES)), *extra_args]
            limit = setup.get("limit", LIMIT)
            seen = {}
            code, alive, windows, took, ended = run(exe, iso, extra, env, folder, limit,
                                                    reader_probe(folder, seen) if setup.get("reader") else None)
            text = log.read_text(encoding="utf-8", errors="replace") if log.is_file() else ""
            report_file, dump = folder / CRASH_FILES[0], folder / CRASH_FILES[1]
            report = report_file.read_text(encoding="utf-8", errors="replace") if report_file.is_file() else ""
            problems = []
            if took < setup.get("least", 0.0):
                problems.append(f"ended after {took:.1f} s, before the {setup['least']:.0f} s it must wait")
            if "test: crash armed" not in text:
                # Not a public build (that was asked above), so the switch must have worked.
                problems.append("the log has no 'test: crash armed' line" +
                                (" (--print-info could not be read)" if public is None else ""))
            if alive:
                problems.append(f"still running after {took:.0f} s (ended it)")
            if windows:
                problems.append(f"showed a window {windows}")
            if code != code_wanted:
                problems.append(f"exit {exit_text(code)}, expected {exit_text(code_wanted)}")
            if head is None:
                if report_file.exists() or dump.exists():
                    problems.append(f"left a crash report: {report[:120]!r}")
                if "CRASH:" in text or "FATAL:" in text:
                    problems.append("the log has a CRASH or FATAL line")
            else:
                if not report.startswith(head):
                    problems.append(f"melee_port_crash.txt does not start with {head!r}: {report[:120]!r}")
                if not linux and (not dump.is_file() or dump.stat().st_size < 1024):
                    problems.append("no minidump")
                if thread and thread not in report:
                    problems.append(f"the report does not say {thread}")
                stacks = setup.get("stacks", 3)
                if sum(1 for line in report.splitlines() if line.startswith("stack ")) < stacks:
                    problems.append(f"fewer than {stacks} stack lines in the report")
                if head.split(":")[0] + ":" not in text:
                    problems.append("the log has no CRASH or FATAL line")
            for want in more:
                where, _, needle = want.partition(":")
                absent = where.startswith("!")
                where = where.lstrip("!")
                if (needle in (report if where == "report" else text)) == absent:
                    problems.append(f"the {'report' if where == 'report' else 'log'} has {'a' if absent else 'no'} {needle!r}")
            if setup.get("replay"):
                problems += replay_problems(folder, linux, setup.get("late_close", False))
            if setup.get("reader"):
                problems += reader_problems(folder, seen)
            if setup.get("hung"):
                problems += hung_problems(folder, ended)
                problems += next_start_problems(exe, iso, [*common, "--frames", "120"],
                                                base_env, folder)
            if problems:
                failures.append(f"{name}: " + "; ".join(problems))
                tail = [l for l in text.splitlines() if "test:" in l or "CRASH" in l or "crash" in l or "replay:" in l][-8:]
                print(f"FAIL {name} ({took:.1f} s): {'; '.join(problems)}\n    " + "\n    ".join(tail))
            else:
                first = report.splitlines()[0][:90] if report else "no report, as wanted"
                if linux and kind == "guard-page":
                    first = "a Windows kind: the game says so and plays on"
                print(f"ok   {name}: exit {exit_text(code)} in {took:.1f} s, {first}")
    if failures:
        raise SystemExit("\n".join(failures))
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    sys.exit(check(sys.argv[1]))
