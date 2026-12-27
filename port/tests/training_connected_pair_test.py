"""Warm up in Training Mode while connected, then play: two Direct clients on loopback.

Both players search from Training Mode, so they connect without having locked in. P1 locks in, opens
Training with Y and comes straight back, still locked in. Then it trains while P2 chats, and P2 locking in
brings P1 back into game one. P1 loses it, picks the stage, trains, comes back with L+R+Z, and P2 locking in
while P1 is in the drill list starts game two.
--case leave: P2 disconnects during P1's drill instead. P1 stays in the drill and finds P2 again. P1 has
chat off there.
"""
import argparse
import os
from pathlib import Path
import re
import sys
import tempfile

from game_launch import OFFLINE_STUBS, SKIP, fresh_env, port_base, require_disc
from online_quad import direct_games_done, main as run_pair

# Online menu, back to 1-P Mode, Training Mode CE's list, then Direct with the recent connect code.
SEARCH = [(330, "B"), (400, "DU"), (450, "A"), (570, "Z"), (600, "A"), (630, "Y"), (660, "START")]
# Zelda: her icon starts every online select on Sheik, so P1 also clicks the select's own Zelda picture.
ZELDA_HAND = "11.45,11.5,0,-14.7,-21.2,130"
STAGES = {0x2, 0x3, 0x8, 0x1C, 0x1F, 0x20}
MAX_WAIT = 240   # frames P2's match may wait for P1 to come back; Slippi gives up after 420


def presses(steps):
    """(frame, buttons) or (frame, buttons, frames held)."""
    return "".join(f"{step[0]} {step[1]}\n{step[0] + (step[2] if len(step) > 2 else 6)}\n" for step in steps)


def chat(at, *messages):
    """Quick-chat messages 20 frames apart, each the D-pad direction of its page, then its own."""
    return [(at + 20 * i + 8 * j, "D" + way, 4) for i, message in enumerate(messages) for j, way in enumerate(message)]


def train(at, again=False):
    """Press Y on the select screen at AT, then start L-Cancel Training, the second drill on General Tech.
    It has no time limit. The list opens on the page last used, and the drill's select keeps its fighter."""
    first = [] if again else [(at + 200, "DR"), (at + 370, "A")]
    return sorted([(at, "Y"), *first, (at + 230, "DD"), (at + 260, "A"), (at + 430, "START"),
                   (at + 560, "sy=50", 8), (at + 590, "A")])


def scripts(case, seconds):
    # P1 looks at the OSD toggles (L in the list, B back) while its search waits for P2's.
    p1 = "0\n" + presses([*SEARCH, (720, "L"), (780, "B")]) + "@scene 8:0\n0\n"
    p2 = "0\n" + presses(SEARCH[:-1] + [(860, "START")]) + "@scene 8:0\n0\n"
    p1 += presses([(60, "A")])
    p2 += presses([(60, "A")])
    # Every game ends with P1 running off the stage.
    fall = "0\n200 sx=127\n860\n"
    if case == "leave":
        p1 += presses([(120, "START"), *train(160)])
        p2 += presses([*chat(1000, "UU"), (1200, "Z", 60), (1400, "START"), (1500, "Z"), (1560, "START")])
        p1 += presses([(1600, "L R Z"), (1660, "A"), (1690, "Y"), (1720, "START"), (2200, "START")])
        return p1 + "@matchrt 1\n" + fall, p2 + "@matchrt 1\n0\n"
    # The second costume, by way of the third, the first and one long press: Y only steps the costume. Locked
    # in, a look at the list and its OSD toggles, left with a Z that stays down well into the select screen,
    # where a hold on it disconnects. X does nothing there any more. Then the drill.
    p1 += presses([(145, "A"), (165, "X"), (185, "X"), (205, "Y"), (235, "Y", 60), (305, "X"), (330, "START"),
                   (380, "Y"), (490, "L"), (550, "B"), (610, "Z", 200), (840, "X"), *train(960)])
    # P2 writes to the OSD toggles, over P1's first return, to the drill list, over the start of the drill and
    # into it, then locks in.
    ready = 1620 + 60 * seconds
    p2 += presses([*chat(500, "UU"), *chat(598, "RR", "RD"), *chat(1040, "UL"), *chat(1536, "UR", "UD", "LU", "LL"),
                   *chat(ready - 200, "LR", "LD", "RU", "RL"), (ready, "START")])
    # A match's clock starts over in the drill after it, so P1's presses are repeated inside it. L+R+Z ends the
    # drill there, START and A do nothing to a locked-in pick, and Y opens the list again, where P2 finds it.
    p1 += "@matchrt 1\n" + fall
    p1 += presses([(880, "L R Z"), (900, "START"), (1020, "sy=50", 8), (1050, "A"), *train(1240, again=True)])
    p2 += "@matchrt 1\n0\n" + presses([(3230, "START")])
    return p1 + "@matchrt 2\n" + fall, p2 + "@matchrt 2\n0\n"


def in_order(log, markers, where):
    at = 0
    for marker in markers:
        found = log.find(marker, at)
        assert found >= 0, f"missing or out of order: {marker!r}, see {where}"
        at = found + len(marker)


def run(exe, iso, dll, out, port, args):
    env = fresh_env("MELEE_TEST_", "QUAD_SLOT", **OFFLINE_STUBS, MELEE_AGENT_COPY="1", MELEE_GAME_DLL=str(dll),
                    MELEE_ONLINE_TEST_STOCKS="1", MELEE_ONLINE_TEST_TIMER="60",
                    MELEE_TEST_CHAT_NAMES='["Ana", "Ben"]', MELEE_TEST_CHAT_TRACE="1")
    games = 1 if args.case == "leave" else 2
    paths = []
    # Without P1's setup hash, P2's match does not wait for P1 on the select screen, as a Slippi player's does not.
    picks = ("MELEE_TEST_CSS_CHAR=2" if args.case == "leave" else
             f"MELEE_TEST_CSS_HAND={ZELDA_HAND} MELEE_TEST_NO_SETUP_HASH=1",
             "MELEE_TEST_CSS_CHAR=19")
    for i, (script, pick) in enumerate(zip(scripts(args.case, args.seconds), picks)):
        player = out / f"p{i + 1}"
        player.mkdir(parents=True, exist_ok=True)
        (player / "pad.txt").write_text(script, encoding="ascii")
        # Leaving for a drill between games is not the end of the session, which this setting acts on.
        chat_off = "quickchat 2\n" if args.case == "leave" and i == 0 else ""
        (player / "settings.ini").write_text("online_return_training 1\n" + chat_off, encoding="ascii")
        paths.append(str(player / "pad.txt"))
        env[f"QUAD_SLOT{i}_ENV"] = pick
        env[f"QUAD_SLOT{i}_CWD"] = str(player)
        env[f"QUAD_SLOT{i}_EXTRA"] = "--load-settings --sysgen-data-dir sysgen --card-dir card" + (
            f" --window 1280x960 --aspect 4:3 --capture {(player / 'shot.ppm').as_posix()} --capture-every {args.capture}"
            if args.capture else " --headless")
    if args.peer:
        env["QUAD_SLOT1_ENV"] += f" MELEE_GAME_DLL={args.peer.with_name('melee_game.dll')}"
    frames = 8000 + 60 * args.seconds
    status = run_pair(["--slippi-direct", "--engines", f"{exe},{args.peer or exe}", "--scripts", ",".join(paths),
                       "--iso", str(iso), "--frames", str(frames), "--timeout", str(frames / 50), "--base-port", str(port),
                       "--out", str(out), "--stagger", "0.15", "--extra", "--fighters-dir", "none"],
                      environ=env, ready=lambda logs: direct_games_done(logs, games, replays=True))
    assert status == 0, f"pair failed, see {out}"
    logs = [(out / f"p{i}/port.log").read_text(errors="replace") for i in (1, 2)]
    where = out / "p1/port.log"
    opened = ["training queue: staying connected in mode 2", "training queue: opening Training Mode CE event select"]
    started = ["[tmce] starting drill lcancel", "scene: major 2B minor 01"]
    ready = "opponent locked in during major "
    back = ["back on character select with the same connection", "scene: major 08 minor 00"]
    game = "slippi: online game starts"
    toggles = "[tmce] opening the OSD toggles"
    in_order(logs[0], ["training queue: started mode 2", toggles, "training queue: match found"], where)
    if args.case == "play":
        assert "canceled in Training Mode" not in logs[0], f"P1's search or connection was canceled, see {where}"
    if args.case == "leave":
        lost = "training queue: Opponent disconnected"
        in_order(logs[0], [*opened, *started, lost, "training queue: started mode 2 in Training Mode",
                           "training queue: match found in major 43, scene 1", "scene: major 08 minor 00", game], where)
        assert "scene:" not in logs[0].partition(lost)[2].partition("match found")[0], f"P1 left its drill, see {where}"
        # Chat off: P1 sees nothing, and P2 hears so from the drill, before it leaves and comes back.
        assert "[chat] received" not in logs[0] and "[chat] drawn" not in logs[0], f"P1 saw chat, see {where}"
        in_order(logs[1], ["[chat] sent 88: ", "[chat] received 10: ", "[chat] loaded ticket 2"], out / "p2/port.log")
    else:
        stage = "scene: major 08 minor 01"
        in_order(logs[0], [*opened, toggles, *back, *opened, *started, ready + "43, scene 1", *back, game, stage,
                           *opened, *started, *back, *opened, ready + "1, scene 0", *back,
                           "online css: is_winner 0, chose_stage 1", game], where)
        assert logs[0].count(stage) == 1, f"P1 had to pick the stage again, see {where}"
        # Every message is shown once, in order, where P1 is at the time.
        sent = re.findall(r"\[chat\] sent (\w+)", logs[1])
        assert len(sent) == 12 and re.findall(r"\[chat\] received (\w+)", logs[0]) == sent, f"chat lost, see {where}"
        assert logs[0].count("[chat] drawn 3bbdff: Ben: ") == len(sent), f"chat not drawn, see {where}"
        chat_log = re.sub(r"\[chat\] received (\w+)", r"chat \1.", logs[0])
        in_order(chat_log, [opened[1], toggles, "chat 88.", back[0], opened[1], "chat 81.", started[0], "chat 28.", ready], where)
        for part in logs[0].split("[tmce] starting drill")[1:]:
            assert "online frame" not in part.partition("back on character select")[0], f"online work in a drill, see {where}"
    for i, log in enumerate(logs, 1):
        connections = 2 if args.case == "leave" else 1
        assert log.count("slippi: online connection successful") == connections, f"P{i} reconnected"
        played = log.split(game)[1:]
        assert len(played) == games and all("checksums agree through frame" in part for part in played), f"P{i} games"
        assert log.count("replay: recording online game ") == games, f"P{i} recorded a drill as an online game"
        if args.case == "leave":
            continue
        setups = re.findall(r"match setup .*?stage (\d+) .*?P1 char (\d+) color (\d+)", log)
        assert len(setups) == 2 and all((char, color) == ("18", "1") for _, char, color in setups), setups
        assert all(int(stage) in STAGES for stage, _, _ in setups), setups
    # Both are locked in before P1 is back: P2's match waits for it on frame 1.
    waits = [int(frames) for frames in re.findall(r"online game summary: .*?(\d+) stalled frames", logs[1])]
    assert len(waits) == games and max(waits) < MAX_WAIT, f"P2 waited {waits} frames for P1, see {where}"
    print(f"PASS: {args.case}, P2 waited {waits} frames for P1", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--case", choices=("play", "leave"), default="play")
    parser.add_argument("--seconds", type=int, default=15, help="length of the first drill, 15 or more")
    parser.add_argument("--peer", type=Path, help="run P2 on this older client")
    parser.add_argument("--capture", type=int, help="capture every N presented frames")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    disc = require_disc(args.exe)
    if disc is None:
        return SKIP
    with tempfile.TemporaryDirectory(prefix="mu_training_connected_") as temp:
        run(*disc, (args.out or Path(temp)).resolve(), port_base(80), args)
    return 0


if __name__ == "__main__":
    sys.exit(main())
