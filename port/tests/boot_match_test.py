"""Verify seeded direct boot, frame-zero input and parity with the VS menus."""
import csv
import hashlib
import os
import re
import struct
import sys
import tempfile
from pathlib import Path

from clean_replay_takeover_test import events
from game_launch import require_disc
from match_digest_test import HERE, SKIP, compare, read_digest_csv, run_game
from replay_compare import compare_posts, parse_slp

MATCH = "31:11/x1:13/c7/x2"
SEED = "0x12345678"
VS = (2, 2)
MATCH_FRAMES = 240


def match_setup(run):
    replay, = (run / "Replays").rglob("*.slp")
    start, post, _ = parse_slp(replay)
    assert post, "recording contains no simulated match"
    assert not any(start[0x161:0x1A1] + start[0x1A5:0x2BD]), "local tag or online identity in offline match"
    info = start[5:0x13D]  # Game Start's console-layout Game Info (mu_record_start.inc).
    setup = {
        "match kind": info[0] >> 5,
        "x0_3": (info[0] >> 2) & 7,
        "timer enabled": (info[0] >> 1) & 1,
        "timer counts up": info[0] & 1,
    }
    flag_names = {(1, 6): "timer shows hours", (1, 7): "friendly fire", (2, 0): "stock mode",
                  (2, 3): "single button", (2, 4): "pause disabled", (4, 1): "VS mode"}
    for byte in range(1, 6):
        for bit in range(8):
            setup[flag_names.get((byte, bit), f"x{byte}_{bit}")] = (info[byte] >> (7 - bit)) & 1
    for name, offset, fmt in (
        ("x6", 6, "B"), ("x7", 7, "B"), ("teams", 8, "B"), ("x9", 9, "B"), ("xA", 10, "B"),
        ("item frequency", 11, "b"), ("self-destruct penalty", 12, "b"), ("xD", 13, "B"),
        ("stage", 14, "H"), ("time limit", 0x10, "I"), ("x14", 0x14, "B"), ("x18", 0x18, "I"),
        ("x1C_pad", 0x1C, "I"), ("item mask", 0x20, "Q"), ("x28", 0x28, "i"),
        ("x2C", 0x2C, "f"), ("damage ratio", 0x30, "f"), ("game speed", 0x34, "f"),
    ):
        setup[name], = struct.unpack_from(">" + fmt, info, offset)

    for index in range(6):
        p = info[0x60 + index * 0x24:0x60 + (index + 1) * 0x24]
        slot = f"P{index + 1}"
        setup[f"{slot} slot type"] = p[1]
        if p[1] in (0, 1):
            setup[f"{slot} fighter"] = p[0]
            setup[f"{slot} stocks"] = p[2]
            setup[f"{slot} costume"] = p[3]
        if p[1] == 1:
            setup[f"{slot} CPU kind"] = p[0xE]
            setup[f"{slot} CPU level"] = p[0xF]
    return setup


def check_run(run, direct):
    log = (run / "port.log").read_text(encoding="utf-8", errors="replace")
    scenes = [(int(major, 16), int(minor, 16), int(frame))
              for major, minor, frame in re.findall(r"^scene: major (\w+) minor (\w+) \(frame (\d+)\)",
                                                    log, re.MULTILINE)]
    # The host can present an uninitialized scene before the game chooses its first major.
    scenes = [scene for scene in scenes if scene[:2] != (0, 0)]
    if direct:
        assert scenes and all(scene[:2] == VS for scene in scenes), scenes
    else:
        vs_scenes = [scene[:2] for scene in scenes if scene[0] == VS[0]]
        assert vs_scenes[:3] == [(2, 0), (2, 1), VS], scenes  # CSS, SSS, then VS.
    assert "rng-seed: forced (VS item-setup boundary)" in log

    if direct:
        with (run / "input.csv").open(newline="") as input_log:
            a_retraces = {int(row["retrace"]) for row in csv.DictReader(input_log)
                          if row["port"] == "1" and int(row["buttons"], 16) & 0x100}
        first_input = re.search(r"bootMatch: first VS input at retrace (\d+)", log)
        assert first_input and a_retraces == {int(first_input[1])}, (a_retraces, scenes)
    return match_setup(run)


def match_digest(run):
    digest = run / "digest.csv"
    frames = read_digest_csv(digest, digest.read_text(encoding="ascii"))
    return {i: frames[i] for i in range(MATCH_FRAMES)}


def run_match(exe, iso, run, env, script, direct):
    extra = ["--match", MATCH, "--rng-seed", SEED, "--script", str(script),
             "--frames", "450" if direct else "1850"]
    if direct:
        extra += ["--boot-match", "--input-log", str(run / "input.csv"), "--replay-month-folders"]
    code = run_game(exe, iso, run, env, extra)
    assert code == 0, (run.name, code, (run / "port.log").read_text(errors="replace")[-3000:])
    return check_run(run, direct)


def check_offline_replays(exe, iso, root, env, script):
    source, = (root / "normal-direct" / "Replays").glob("????-??/Game_*.slp")
    playback = root / "played-back"
    assert run_game(exe, iso, playback, dict(env, MELEE_REPLAY_SAVE_WATCHED="1"),
                    ["--replay", str(source), "--frames", "1500"]) == 0
    assert "replay: playback finished" in (playback / "port.log").read_text(errors="replace")
    copy, = (playback / "Replays").glob("*.slp")
    result = compare_posts(parse_slp(source)[1], parse_slp(copy)[1])
    assert result["gate_pass"], result
    assert len(list(events(source, 0x39))) == 1, "closing mid-match must finalize the file"
    # CPU decisions can change the random seed between frame start and fighter input.
    def input_seeds(path):
        return [event[1:11] for event in events(path, 0x37)]  # frame, port, follower and seed
    assert input_seeds(source) == input_seeds(copy)

    disabled = root / "disabled"
    assert run_game(exe, iso, disabled, env, ["--load-settings", "--boot-match", "--match", MATCH,
                    "--rng-seed", SEED, "--script", str(script), "--frames", "450"],
                    settings="discordon 0\nreplay_offline 0\nslippi_spectator 1\n") == 0
    assert match_digest(disabled) == match_digest(root / "normal-direct")
    assert not list(disabled.rglob("*.slp*")), "broadcast-only match wrote a file"


def main(exe):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    env = {k: v for k, v in os.environ.items() if not k.startswith("MELEE_TEST_")}
    env.update(MELEE_GAME_DLL=str(dll), MELEE_AGENT_COPY="1", MELEE_NO_GC_ADAPTER="1")
    with tempfile.TemporaryDirectory(prefix="mu_boot_match_") as temp:
        root = Path(temp)
        direct_script = root / "direct.txt"
        menu_script = root / "menus.txt"
        match_input = "0 A\n1\n180 sx=80\n196 B\n199\n"
        direct_script.write_text(match_input, encoding="ascii")
        menu_input = (HERE / "fixtures" / "digest_vs.txt").read_text(encoding="ascii").split("@match\n", 1)[0]
        menu_script.write_text(menu_input + "@match\n" + match_input, encoding="ascii")

        direct = run_match(exe, iso, root / "normal-direct", env, direct_script, True)
        menu = run_match(exe, iso, root / "normal-menu", env, menu_script, False)
        assert direct.keys() == menu.keys(), (direct.keys() ^ menu.keys())
        differences = {field: (direct[field], menu[field]) for field in direct if direct[field] != menu[field]}
        assert not differences, ("direct, menu", differences)
        expected = {"stage": 31, "P1 fighter": 11, "P1 slot type": 0, "P1 costume": 1,
                    "P2 fighter": 13, "P2 slot type": 1, "P2 costume": 2, "P2 CPU level": 7,
                    "P1 stocks": 4, "P2 stocks": 4, "stock mode": 1, "timer enabled": 1,
                    "time limit": 480, "friendly fire": 1}
        expected.update({f"P{slot} slot type": 3 for slot in range(3, 7)})
        assert {field: direct[field] for field in expected} == expected, direct
        print(f"All {len(direct)} recorded setup fields match the VS menus")
        check_offline_replays(exe, iso, root, env, direct_script)

        run_match(exe, iso, root / "normal-repeat", env, direct_script, True)
        runs = [(name, match_digest(root / name)) for name in ("normal-direct", "normal-repeat")]
        same, result = compare(runs)
        assert same, result
        digest = hashlib.sha256(repr(runs[0][1]).encode()).hexdigest()
        print(f"{result}, SHA-256 {digest}")
        print("First VS frame received script frame 0. Replay verified Battlefield, Ness costume 1, "
              "and level 7 Pikachu costume 2.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
