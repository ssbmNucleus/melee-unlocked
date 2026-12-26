"""Exercise Tracker's Watch path with the replay HUD and a scripted live controller."""
# SPDX-License-Identifier: GPL-2.0-or-later
from dataclasses import dataclass
import csv
import gzip
import os
from pathlib import Path
from statistics import median
import sys
from struct import unpack_from
import tempfile
import time

from game_launch import OFFLINE_STUBS, ROOT, SKIP, fresh_env, require_disc
from agent_launch import launch_agent, wait_for_log_line
from replay_compare import parse_slp
from replay_refusal_test import write_slp

FIXTURES = Path(__file__).with_name("fixtures")
PLAYBACK_SYS = ROOT / "port/slippi_sys_playback"
FIRST_PLAYABLE = -39
LIVE_BUTTONS = 0x0040  # L: a fighter input which the watcher does not bind
Z_GRAB = 0x80000110  # Z, A, and the fighter's combined shoulder flag


@dataclass(frozen=True)
class Case:
    name: str
    replay: Path
    frame: int
    port: int = 1
    clean: bool = False
    seeks: tuple = ()
    play: int = 40
    check_state: bool = False
    retry: bool = False
    speed: str = "1"


def close_window(pid):
    import ctypes
    from ctypes import wintypes

    user32 = ctypes.windll.user32
    user32.GetWindowThreadProcessId.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
    user32.GetClassNameW.argtypes = (wintypes.HWND, wintypes.LPWSTR, ctypes.c_int)
    user32.PostMessageW.argtypes = (wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)
    sent = False

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def visit(window, _):
        nonlocal sent
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(window, ctypes.byref(owner))
        if owner.value == pid:
            window_class = ctypes.create_unicode_buffer(32)
            user32.GetClassNameW(window, window_class, len(window_class))
            if window_class.value == "MeleePortWindow":
                sent = bool(user32.PostMessageW(window, 0x0010, 0, 0))  # WM_CLOSE
                return False
        return True

    user32.EnumWindows(visit, 0)
    return sent


def run(exe, iso, out, env, extra, *, sys_dir=None, until=None, settle=0):
    windows = os.name == "nt"
    expected_exit = 4 if until and windows else 0
    with launch_agent(exe, iso, out, timeout=35, env=env, extra=extra, sys_dir=sys_dir,
                      user_dir="User/Slippi", finish_on_request=until is not None and not windows) as game:
        signaled = False
        if until and wait_for_log_line(game.log_path, until, 24, process=game.process):
            if settle:
                time.sleep(settle)
            if windows:
                signaled = close_window(game.process.pid)
            else:
                game.finish_file.touch()
                signaled = True
        code = game.wait()
        log = game.log_path.read_text(encoding="utf-8", errors="replace") if game.log_path.exists() else ""
        crash = out / "melee_port_crash.txt"
        assert code == expected_exit and not game.timed_out and not crash.is_file(), (
            f"exit {code}, expected {expected_exit}, timed out {game.timed_out}, run folder {out}\n"
            + (crash.read_text(errors="replace") if crash.is_file() else log[-5000:]))
        assert "after the window was closed (the game is stuck)" not in log, log[-4000:]
        assert not until or (signaled and (windows or "test: fixture requested shutdown" in log)), (
            f"did not reach live frame {until!r} and shut down on request\n{log[-2500:]}")
        return log


def record(exe, iso, root, env, name, match, inputs, frames):
    out = root / name
    out.mkdir()
    pad = out / "pad.txt"
    pad.write_text(inputs, encoding="ascii")
    run(exe, iso, out, env, ["--headless", "--fast", "--boot-match", "--match", match,
                            "--rng-seed", "0x12345678", "--record-native", "--script", str(pad),
                            "--frames", str(frames), "--replay-dir", str(out / "Replays"),
                            "--fighters-dir", "none", "--no-remember-iso"])
    replay, = (out / "Replays").glob("*.slp")
    return replay


def events(replay, event):
    raw = replay.read_bytes()
    end = 15 + int.from_bytes(raw[11:15], "big")
    start = 16 + raw[16]
    sizes = {raw[i]: int.from_bytes(raw[i + 1:i + 3], "big") for i in range(17, start, 3)}
    while start < end:
        size = sizes[raw[start]] + 1
        if raw[start] == event:
            yield raw[start:start + size]
        start += size


def frame_of(event):
    return int.from_bytes(event[1:5], "big", signed=True)


def record_stadium(exe, iso, root, env):
    """A seeded retail game with four ports, including humans outside P1, and a stock loss."""
    replay = record(exe, iso, root, env, "record-stadium", "3:2/c1:9:0:20",
                    "0\n0 p=2\n0 p=3\n0 p=4\n180 p=2 sx=127\n285 p=2\n"
                    "5000 p=2 START\n5012 p=2 L R A START\n5024 p=2\n", 5100)
    start, post, _ = parse_slp(replay)
    assert [start[0x66 + i * 36] for i in range(4)] == [1, 0, 0, 0]
    assert int.from_bytes(start[0x13:0x15], "big") == 3
    return replay, post


def watch_args(replay, out):
    # Tracker Watch uses the threaded renderer and isolated playback data paths.
    return ["--replay", str(replay), "--threaded-renderer", "--fighters-dir", "none",
            "--no-remember-iso", "--sysgen-data-dir", str(out), "--shader-cache", str(out.parent / "shaders"),
            "--replay-dir", str(out / "Replays"), "--load-settings", "--pc-settings"]


def check_watching(exe, iso, root, env, name, replay):
    out = root / name
    out.mkdir()
    args = watch_args(replay, out)
    if name == "paused-home-repaints":
        trace = out / "presentations.csv"
        log = run(exe, iso, out, dict(env, MELEE_TEST_REPLAY_CONTROLS="pause@165:300,restart@165",
                                     MELEE_REPLAY_SAVE_WATCHED="1"),
                  args + ["--frame-times", str(trace)], sys_dir=PLAYBACK_SYS,
                  until="(from 165,", settle=0.5)
        line = next(line for line in log.splitlines() if "replay: jumped to frame" in line and "(from 165," in line)
        landed = int(line.split("jumped to frame ")[1].split()[0])
        with trace.open(newline="") as file:
            shown = [int(row["source_match_frame"]) for row in csv.DictReader(file)]
        # The renderer's match counter is zero throughout the intro (negative Slippi frames).
        assert shown and max(shown) >= 150 and shown[-1] == max(0, landed - 1), (
            f"{line}, but the final presented frames were {shown[-10:]}")
        recording, = (out / "Replays").glob("*.slp")
        assert list(events(recording, 0x39)), "the watched copy was saved without a Game End"
    else:
        _, post, _ = parse_slp(replay)
        last = max(post)
        control = f"fwd@{last + 1}" if name == "forward-during-game-end" else f"seek@{last + 1}:{last}"
        log = run(exe, iso, out, dict(env, MELEE_TEST_REPLAY_CONTROLS=control), args, sys_dir=PLAYBACK_SYS)
        assert f"the recording ends at frame {last}" in log and "replay: jumped to frame" not in log, log[-3500:]


def check_replay_speed(exe, iso, root, env, replay):
    out = root / "replay-speed"
    out.mkdir()
    trace = out / "presentations.csv"
    controls = "speed@30:0.4x,seek@65:110,speed@135:0.2x,step@155:3,speed@175:1x"
    log = run(exe, iso, out, dict(env, MELEE_TEST_REPLAY_CONTROLS=controls),
              watch_args(replay, out) + ["--replay-speed", "0.25", "--fps", "60", "--frame-mode", "authored",
                                         "--frame-times", str(trace)], sys_dir=PLAYBACK_SYS)
    for event in ("speed 0.25x at frame -123", "speed 0.4x at frame 30", "jumped to frame 110 (from 65,",
                  "speed 0.2x at frame 135", "paused at frame 155", "resumed at frame 158", "speed 1x at frame 175"):
        assert f"replay: {event}" in log, log[-4000:]
    assert "resim frames 0" in log, log[-4000:]
    first_present = {}
    elapsed = 0.0
    with trace.open(newline="") as file:
        for row in csv.DictReader(file):
            elapsed += float(row["interval_ms"])
            if (row["source_scene_major"], row["source_scene_minor"]) == ("14", "1"):
                first_present.setdefault(int(row["source_match_frame"]), elapsed)
    # Slow motion must pace the simulation, including the frames just after a seek at the same rate.
    for start, end, speed in ((10, 25, 0.25), (37, 57, 0.4), (114, 130, 0.4), (139, 150, 0.2), (181, 205, 1.0)):
        period = median((first_present[frame + 4] - first_present[frame]) / 4
                        for frame in range(start, end - 3)
                        if frame in first_present and frame + 4 in first_present)
        assert abs(period * speed - 1000 / 60) < 4, (speed, start, end, period)


def check(exe, iso, root, env, case):
    out = root / case.name
    out.mkdir()
    (out / "settings.ini").write_text(f"clean_replays {int(case.clean)}\ndiscordon 0\n", encoding="ascii")
    pad = out / "pad.txt"
    inputs = "@match\n0 L sx=55\n"
    back = case.name == "close-after-back-to-watching"
    cpu_input = case.name == "cpu-p1-live-input"
    if back:
        inputs = "@scene 0x0e\n@match\n0 L sx=55\n115 L START sx=55\n190\n"
    if cpu_input:
        # Throw the grabbed opponent, then short-hop for a dodge and a separate aerial landing.
        inputs = ("@scene 0x0e\n@match\n0\n110 Z sx=8 sy=8 cx=8 cy=8\n120\n130 L l=1\n135\n"
                  "140 sy=100\n144\n220 X\n221\n230 Z\n236\n320 X\n321\n327 A\n329\n"
                  "335 Z\n337\n339 Z\n341\n343 Z\n345\n347 Z\n349\n")
    if case.retry:
        inputs += "250 L START sx=55\n258 L sx=55\n"
    pad.write_text(inputs, encoding="ascii")
    controls = [f"seek@{source}:{target}" for source, target, _ in case.seeks]
    if case.name != "past-game-end":
        controls.append(f"pause@{case.frame}:300")
    controls.append(f"speed@{case.frame + case.play}:0.5x")
    presses = {1: "", 2: "-110:D,", 3: "-110:D,-90:D,", 4: "-110:U,"}[case.port]
    env = dict(env, MELEE_TEST_REPLAY_CONTROLS=",".join(controls),
               MELEE_TEST_REPLAY_PRESS=f"{presses}p{case.frame}:A")
    args = watch_args(case.replay, out) + ["--script", str(pad), "--input-log", str(out / "input.csv"),
                                          "--replay-speed", case.speed]
    until = (f"replay: jumped to frame {case.frame} (from " if back
             else f"replay: speed 0.5x at frame {case.frame + case.play}")
    log = run(exe, iso, out, env, args, sys_dir=PLAYBACK_SYS, until=until)
    for source, _, expected in case.seeks:
        assert f"replay: jumped to frame {expected} (from {source}," in log, log[-3500:]
    assert f"replay: paused at frame {case.frame}" in log, log[-3500:]
    assert f"replay: takeover of P{case.port} from frame {case.frame}" in log, log[-3500:]
    if case.speed != "1":
        assert f"replay: speed 1x at frame {case.frame}" in log, log[-3500:]
    if case.retry:
        assert f"replay: takeover retried from frame {case.frame}" in log, log[-3500:]
        assert f"replay: jumped to frame {case.frame} (from " in log.split("takeover retried from frame", 1)[1]
    recording, = (out / "Replays").glob("*.slp")
    assert list(events(recording, 0x39)), "the live attempt was saved without a Game End"
    if back:
        assert f"replay: back to watching from frame {case.frame}" in log, log[-3500:]
        return
    _, post, pre = parse_slp(recording)
    _, original_post, original = parse_slp(case.replay)
    player = case.port - 1, 0
    if case.check_state:
        before = case.frame - 1
        assert post[before][player]["state"] == original_post[before][player]["state"], (
            f"P{case.port} did not reach the recorded action state before takeover")
    assert max(post) >= case.frame + case.play - 1, "live match stopped advancing"
    if cpu_input:
        live = {frame: ports[player] for frame, ports in pre.items()
                if frame >= case.frame and player in ports}
        z = [pad for pad in live.values() if pad["buttons"] & 0x10]
        assert z, "the live Z inputs were not saved"
        stick = max(abs(pad[axis]) for pad in z for axis in ("jx", "jy", "cx", "cy"))
        assert stick == 0 and all(pad["buttons"] & Z_GRAB == Z_GRAB and pad["trig"] > 0 for pad in z), (
            f"Z sample {z[0]}, largest stick value {stick}")
        l = [pad for pad in live.values() if pad["buttons"] & LIVE_BUTTONS]
        assert l and all(pad["trig"] == 1 for pad in l), f"digital L did not reach full trigger: {l}"
        actions = {ports[player]["state"] for frame, ports in post.items() if frame >= case.frame and player in ports}
        assert actions.intersection((212, 214)), f"Z did not grab: {sorted(actions)}"
        assert 236 in actions, f"Z did not air dodge: {sorted(actions)}"
        assert any(frame_of(e) >= 320 and e[5:7] == b"\0\0" and e[0x33] == 1 for e in events(recording, 0x38)), (
            f"Z did not L-cancel: {sorted(actions)}")
        return
    assert any(
        pad["buttons"] & LIVE_BUTTONS == LIVE_BUTTONS
        and original.get(frame, {}).get(player, {}).get("buttons", 0) & LIVE_BUTTONS != LIVE_BUTTONS
        for frame, ports in pre.items()
        if case.frame <= frame < case.frame + case.play and (pad := ports.get(player))
    ), (f"P{case.port}'s live inputs are absent from the saved recording. "
        f"Game pad samples: {sample_inputs(out / 'input.csv', case.port)}. "
        f"Recorded buttons: {sorted({ports[player]['buttons'] for frame, ports in pre.items() if frame >= case.frame and player in ports})}.")


def sample_inputs(path, port):
    with path.open(newline="") as file:
        return sorted({row["buttons"] for row in csv.DictReader(file) if int(row["port"]) == port})


def main(exe):
    found = require_disc(exe)
    if found is None:
        return SKIP
    exe, iso, dll = found
    env = fresh_env(**OFFLINE_STUBS, MELEE_GAME_DLL=str(dll), MELEE_NO_GC_ADAPTER="1")
    # Keep run folders on the test machine so a failed case leaves its log and crash stack.
    root = Path(tempfile.mkdtemp(prefix="mu_replay_takeover_", dir=Path.cwd()))
    print(f"Takeover run folder: {root}", flush=True)
    synthetic = write_slp(root / "neutral.slp", 32, [(2, 0, 1), (9, 0, 18)], frames=420)
    retail = root / "te-no-screen-rumble.slp"
    retail.write_bytes(gzip.decompress((FIXTURES / "te-no-screen-rumble.slp.gz").read_bytes()))
    cases = [
        Case("clean-forward-p1", synthetic, 180, clean=True, seeks=((10, 180, 180),)),
        Case("first-playable", synthetic, FIRST_PLAYABLE),
        Case("midgame-rewind", synthetic, 30, clean=True, seeks=((-10, 150, 150), (165, 30, 30)), speed="0.2"),
        Case("checkpoint-rewind", synthetic, -2, seeks=((-10, 150, 150), (165, -2, -2))),
        Case("close-during-takeover", synthetic, 100, seeks=((10, 100, 100),)),
        Case("close-after-back-to-watching", synthetic, 100),
    ]
    failures = []
    try:
        stadium, post = record_stadium(exe, iso, root, env)
        last = max(post)
        dead = next(frame for frame, ports in post.items() if frame > 0
                    and (player := ports.get((1, 0))) and 0 <= player["state"] <= 10)
        transition = next(frame_of(e) + 1 for e in events(stadium, 0x41)
                          if e[5:7] == bytes([0, 3]) and e[8] in (3, 4, 6, 9))
        print(f"Stadium fixture: last={last}, death={dead}, transformation={transition}, "
              f"Game End={list(events(stadium, 0x39))}", flush=True)
        cases += [
            Case("stadium-transform", stadium, transition, port=3, check_state=True,
                 seeks=((10, transition + 75, transition + 75), (transition + 90, transition, transition))),
            Case("cpu-p1", stadium, 100, seeks=((10, 100, 100),)),
            Case("cpu-p1-live-input", stadium, 100, seeks=((10, 100, 100),), play=270),
            Case("dead-p2", stadium, dead + 1, port=2, seeks=((10, dead + 1, dead + 1),), play=180, check_state=True),
            Case("four-port-p3", stadium, 100, port=3, clean=True, seeks=((10, 100, 100),)),
            Case("four-port-p4", stadium, 100, port=4, seeks=((10, 100, 100),)),
            Case("late-p4", stadium, last - 25, port=4, clean=True, seeks=((10, last - 25, last - 25),)),
            Case("past-game-end", stadium, last, port=4, seeks=((10, last + 600, last),)),
        ]
    except (AssertionError, ValueError, StopIteration) as error:
        failures.append(f"record-stadium: {error}")
    try:
        inputs = (FIXTURES / "digest_vs.txt").read_text(encoding="ascii").split("@match\n", 1)[1]
        nonlegal = record(exe, iso, root, env, "record-nonlegal", "9:2:9",
                          inputs + "\n1010 START\n1022 L R A START\n1035\n", 1150)
        start, post, _ = parse_slp(nonlegal)
        assert int.from_bytes(start[0x13:0x15], "big") == 9
        lag = next(frame_of(e) + 1 for e in events(nonlegal, 0x38)
                   if e[5:7] == bytes([1, 0]) and unpack_from(">f", e, 0x49)[0] > 1)
        stun = next(frame + 1 for frame, players in post.items()
                    if 75 <= players[1, 0]["state"] <= 91)
        cases.extend([
            Case("nonlegal-hitlag-p2", nonlegal, lag, port=2, seeks=((10, lag, lag),), check_state=True),
            Case("nonlegal-hitstun-p2", nonlegal, stun, port=2, clean=True, seeks=((10, stun, stun),), check_state=True),
        ])
    except (AssertionError, ValueError, StopIteration) as error:
        failures.append(f"record-nonlegal: {error}")
    try:
        doubles = record(exe, iso, root, dict(env, MELEE_TEST_BOOT_MATCH_TEAMS="1"),
                         "record-doubles", "32:2:9:0:20",
                         "0\n0 p=2\n0 p=3\n0 p=4\n450 START\n462 L R A START\n474\n", 540)
        start, _, _ = parse_slp(doubles)
        assert start[0x0D] == 1 and [start[0x6E + p * 36] for p in range(4)] == [0, 0, 1, 1]
        cases.append(Case("doubles-p4", doubles, 100, port=4, clean=True, seeks=((10, 100, 100),), play=90, retry=True))
    except (AssertionError, ValueError) as error:
        failures.append(f"record-doubles: {error}")
    refusal = root / "modded-replay-refusal"
    refusal.mkdir()
    with launch_agent(exe, iso, refusal, timeout=20, env=env, sys_dir=PLAYBACK_SYS,
                      extra=["--replay", str(retail), "--threaded-renderer", "--fighters-dir", "none",
                             "--no-remember-iso"]) as game:
        if game.wait() != 5 or game.timed_out or "the match is not started" not in game.log_path.read_text(errors="replace"):
            failures.append("modded-replay-refusal: expected a clean refusal before the match")
    for case in cases:
        try:
            check(exe, iso, root, env, case)
        except (AssertionError, ValueError) as error:
            failures.append(f"{case.name}: {error}")
        else:
            print(f"PASS {case.name}: P{case.port} at {case.frame}, replay saved", flush=True)
    for name in ("paused-home-repaints", "forward-during-game-end", "endpoint-click-during-game-end"):
        try:
            check_watching(exe, iso, root, env, name, synthetic)
        except (AssertionError, ValueError, StopIteration) as error:
            failures.append(f"{name}: {error}")
        else:
            print(f"PASS {name}", flush=True)
    try:
        check_replay_speed(exe, iso, root, env, synthetic)
    except (AssertionError, ValueError) as error:
        failures.append(f"replay-speed: {error}")
    else:
        print("PASS replay-speed", flush=True)
    if failures:
        raise SystemExit("\n".join(failures))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
