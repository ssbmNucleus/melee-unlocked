"""A replay this game cannot play is refused before its match, with one line in the log and exit code 5.

    python port/tests/replay_refusal_test.py <path to melee_source.exe>

Needs the player's own disc (MELEE_TEST_ISO) and the game library: melee_game.dll beside the program,
or MELEE_GAME_DLL naming one (build-sourceport-gcc/melee_game.dll). Without either it says so and exits
77, which ctest counts as skipped. The Sys folder is the source tree's (port/slippi_sys); the three
files generated from the disc go to a scratch folder, as does everything else a run writes.

Each case is a small .slp written here (a Game Start and a few frames, Slippi 3.20.0): a character
that is in no game (external id 40), a stage that is not one (400), a costume past the character's
count, and a replay recorded with two installed fighters (Shulk and Wolf take the external ids 26 and
27, recorded as fighters 27 and 28): without them those ids are Master Hand and a Wireframe, and the
Wireframe is fighter 29 here. Playing such a replay once crashed the game (melee_game.dll+0x275301):
loading the Wireframe's costume passed an int 0 where a pointer ends the list (ftdata.c). And one whose
metadata names its installed fighter by content hash, as a match played online (Slippi online or
--p2p-*) with one is recorded: a replay plays without the installed fighters. Each must
exit 5 within the limit, without a window or a crash report, with the expected line in the log and no
recording written. A Fox and Marth replay made the same way must start its match and exit 0."""
import os
import struct
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "tools"))
from agent_launch import launch_agent  # noqa: E402
from game_launch import fresh_env, require_disc, shared_sysgen_dir, watch_client  # noqa: E402
from print_info_test import CRASH_FILES, visible_windows  # noqa: E402

LIMIT = 90.0
SKIP = 77
REFUSED = 5
VERSION = (3, 20, 0, 0)
# Event payload sizes of Slippi 3.20.0 (Game Start, pre-frame, post-frame, Game End).
SIZES = {0x36: 828, 0x37: 66, 0x38: 92, 0x39: 6}
FIRST_FRAME = -123

# A retail VS match's rules (0x60 bytes: 4 stocks, 8 minutes, items off), the stage at 0xE.
RULES = bytes.fromhex(
    "32018e4cc3000000000000ffff6e0020" "000001e0000000000000000000000000"
    "fffffff80000000f000000003f800000" "3f8000003f8000000000000000000000"
    "00000000000000000000000000000000" "00000000000000000000000000000000")
# A human player (character, slot type 0, 4 stocks, costume 0, ...) and an empty slot (type 3).
PLAYER = bytes.fromhex("020004000000000009007800c0000401" "00000000000000003f8000003f800000" "3f800000")
EMPTY = bytes.fromhex("150304000000ff0009007800c0000401" "00000000000000003f8000003f800000" "3f800000")


def game_info(stage, players):
    """The 0x138-byte block: rules, then six slots. players: [(external id, costume, recorded fighter)]."""
    block = bytearray(RULES)
    struct.pack_into(">H", block, 0xE, stage)
    for i in range(6):
        if i < len(players):
            slot = bytearray(PLAYER)
            slot[0], slot[3], slot[4] = players[i][0], players[i][1], i
        else:
            slot = bytearray(EMPTY)
            slot[4] = i
        block += slot
    assert len(block) == 0x138
    return bytes(block)


def write_slp(path, stage, players, frames=30, codes=b"", footer=b"U\x08metadata{}}", *, spare_bytes=b""):
    """A replay of `frames` frames from the first one: each player stands still, recorded as its fighter.
    `codes`, when given, is its Gecko code list, after Game Start in 512-byte split messages as Slippi
    writes it."""
    sizes_of = dict(SIZES)
    if codes:
        sizes_of.update({0x10: 516, 0x3D: len(codes)})

    def event(command, body):
        payload = bytearray(sizes_of[command])
        payload[:len(body)] = body
        return bytes([command]) + bytes(payload)

    setup = game_info(stage, players)
    if spare_bytes:
        fifth_slot = 0x60 + 4 * 0x24 + 2
        setup = setup[:fifth_slot] + spare_bytes + setup[fifth_slot + len(spare_bytes):]
    start = bytes(VERSION) + setup + struct.pack(">I", 0x5EED1234)
    out = [event(0x36, start)]
    for at in range(0, len(codes), 512):
        block = codes[at:at + 512]
        out.append(event(0x10, block.ljust(512, b"\0") + struct.pack(">HBB", len(block), 0x3D,
                                                                       at + 512 >= len(codes))))
    for frame in range(FIRST_FRAME, FIRST_FRAME + frames):
        for port, (_, _, fighter) in enumerate(players):
            x = -30.0 + 60.0 * port
            pre = struct.pack(">iBBIHfff", frame, port, 0, 0x5EED1234, 14, x, 0.0, 1.0)
            out.append(event(0x37, pre))
            post = struct.pack(">iBBBHfffffBBBBf", frame, port, 0, fighter, 14, x, 0.0, 1.0, 0.0, 60.0,
                               0, 0, 6, 4, 0.0)
            out.append(event(0x38, post))
    out.append(event(0x39, bytes([7, 0xFF])))   # no contest
    sizes = b"".join(bytes([c]) + struct.pack(">H", s) for c, s in sizes_of.items())
    raw = bytes([0x35, 1 + len(sizes)]) + sizes + b"".join(out)
    path.write_bytes(b"{U\x03raw[$U#l" + struct.pack(">I", len(raw)) + raw + footer)
    return path


# What a recording of a match played online with an installed fighter (Slippi online, or --p2p-*) carries
# in its metadata: per port, "<content SHA-256 hex> <name>" (NativeReplayStream::set_nucleus_fighters).
NAMED_ONLINE = b"U\x08metadata{U\x0fnucleusFighters{U\x010SU\x45" + b"ab" * 32 + b" Wolf}}}"

# Fox is external 2 (fighter 1), Marth 9 (fighter 18). Final Destination is stage 32. A sixth item is
# metadata after the events.
UNSUPPORTED_OPTIONS = b"U\x08metadata{U\x0amuOptions3l" + struct.pack(">I", 0x20000000) + b"}}"

CASES = [
    ("unsupported gameplay options", 32, [(2, 0, 1), (9, 0, 18)], REFUSED,
     "needs content this version does not support; the match is not started", UNSUPPORTED_OPTIONS),
    ("unknown character", 32, [(2, 0, 1), (40, 0, 1)], REFUSED, "player 2's character 40 is not in this game"),
    ("unknown stage", 400, [(2, 0, 1), (9, 0, 18)], REFUSED, "stage 400 is not a stage of this game"),
    ("costume past the count", 32, [(2, 9, 1), (9, 0, 18)], REFUSED, "player 1's costume 9 is past the character's"),
    ("installed fighters", 32, [(26, 0, 27), (27, 0, 28)], REFUSED,
     "needs content this version does not support"),
    ("installed fighter named online", 32, [(26, 0, 27), (2, 0, 1)], REFUSED,
     "was recorded with an added fighter", NAMED_ONLINE),
    ("missing stage footer", 65535, [(2, 0, 1), (9, 0, 18)], REFUSED, "Replay stage unknown", b""),
    ("retail match", 32, [(2, 0, 1), (9, 0, 18)], 0, "replay: match starts, stage 32"),
]


def file_stamps(folder):
    return {name: (path.stat().st_mtime_ns if (path := folder / name).is_file() else None) for name in CRASH_FILES}


def run(exe, iso, case, extra, env):
    folder = exe.parent
    before = file_stamps(folder)
    started = time.monotonic()
    with launch_agent(exe, iso, case, timeout=LIMIT, cwd=folder, env=env, extra=extra,
                      user_dir="User/Slippi", settings_path="settings.ini", log_name="replay.log") as game:
        code, alive, windows, _took, _ended = watch_client(game, visible_windows, started=started)
        log = game.log_path
    text = log.read_text(encoding="utf-8", errors="replace") if log.is_file() else ""
    return code, alive, windows, file_stamps(folder) != before, text, time.monotonic() - started


def check(exe):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    sys_dir = HERE.parent / "slippi_sys"
    env = fresh_env(MELEE_GAME_DLL=str(dll.resolve()), MELEE_NO_GC_ADAPTER="1")
    failures = []
    with tempfile.TemporaryDirectory(prefix="mu_replay_refusal_") as scratch:
        for number, (name, stage, players, expected, line, *metadata) in enumerate(CASES):
            case = Path(scratch) / f"case{number}"
            case.mkdir()
            settings = case / "settings.ini"
            settings.write_text("discordon 0\n", encoding="ascii")
            extra = {}
            if metadata and metadata[0] is not None:
                extra["footer"] = metadata[0]
            if len(metadata) > 1:
                extra["spare_bytes"] = metadata[1]
            slp = write_slp(case / "fixture.slp", stage, players, **extra)
            replays = case / "replays"
            sysgen = shared_sysgen_dir(case / "sysgen")
            args = ["--fast", "--sys-dir", str(sys_dir), "--sysgen-data-dir", str(sysgen),
                    "--card-dir", str(case / "Card"), "--replay-dir", str(replays),
                    "--fighters-dir", "none", "--frames", "900", "--replay", str(slp)]
            code, alive, windows, crashed, text, took = run(exe, iso, case, args, env)
            problems = []
            if alive:
                problems.append(f"still running after {took:.0f} s (ended it)")
            if windows:
                problems.append(f"showed a window {windows}")
            if crashed:
                problems.append("wrote a crash report")
            if code != expected:
                problems.append(f"exit {code if code is None or code < 256 else hex(code & 0xFFFFFFFF)}, expected {expected}")
            if line not in text:
                problems.append(f"no log line containing {line!r}")
            if expected == REFUSED:
                if "the match is not started" not in text:
                    problems.append("no refusal line")
                if "match starts" in text:
                    problems.append("started the match")
                if replays.is_dir() and any(replays.iterdir()):
                    problems.append("wrote a recording of a match that never started")
            if problems:
                failures.append(f"{name}: " + "; ".join(problems))
                tail = [l for l in text.splitlines() if "replay" in l or "stopped" in l][-8:]
                print(f"FAIL {name} ({took:.1f} s): {'; '.join(problems)}\n    " + "\n    ".join(tail))
            else:
                print(f"ok   {name}: exit {code} in {took:.1f} s: {line}")
    if failures:
        raise SystemExit("\n".join(failures))
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    sys.exit(check(sys.argv[1]))
