"""Check quick chat across a Direct rematch and local notices in Direct and Unranked.

Each D-pad slot sends its own message, as in Slippi. P1 presses Up, Up: message 0 (88). P1's list in
the match ticket differs from Slippi's defaults at message 0, so both games must show the ticket's
phrase. Both clients must load the ticket on the character select where they connect.
P1's settings still carry a "chatmessages" line from the cut Chat Messages page that bound slot 0 to
message 4: it must be ignored. Agent runs never log in (slippi_agent_lock.h), so no profile is read;
online_chat_lists_test.py checks a profile against a ticket.
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile

from game_launch import fresh_env, port_base, require_disc
from online_quad import direct_games_done, main as run_direct_pair


ROOT = Path(__file__).resolve().parents[2]
PHRASES = [
    "ggs", "one more", "brb", "good luck", "well played", "that was fun", "thanks", "too good",
    "sorry", "my b", "lol", "wow", "gotta go", "one sec", "let's play again later", "bad connection",
]
TICKET_PHRASE = "ticket ggs"
NAMES = ("MaxLengthPlayer", "Ben")
# What the cut Chat Messages page saved for "slot 0 sends message 4". Nothing reads it now.
OLD_BINDINGS = "chatmessages 4123456789abcdef"
CONNECT_CSS = """360 A
368
@scene 8:0
0
80 A
88
300 START
308
410 Z
418
460 START
468
510 A
518
"""
MATCH_RETRACES = "@matchrt\n0\n"
# Other Direct fixtures append inputs timed from the start of a match.
CONNECT = CONNECT_CSS + MATCH_RETRACES
CONNECT_UNRANKED = "100 A\n106\n@scene 8:0\n0\n80 A\n88\n300 START\n308\n"
LOCAL_NOTICES = {1: "Chat is Direct-only in Options", 2: "Chat is off in Options"}


def choose_message(frame, direction):
    return f"{frame} {direction}\n{frame + 6}\n{frame + 60} {direction}\n{frame + 66}\n"


def blocked_presses(frame, direction):
    # Hold for a second, then mash two more directions before the notice expires.
    return f"{frame} {direction}\n{frame + 60}\n{frame + 70} DL\n{frame + 76}\n{frame + 100} DD\n{frame + 106}\n"


def run_pair(exe, iso, dll, out, port, policy=0, games=2, aspect=None, artifacts=None):
    unranked = policy == 1
    mode = "unranked" if unranked else "direct"
    env = fresh_env("MELEE_TEST_", "QUAD_SLOT", MELEE_AGENT_COPY="1", MELEE_ONLINE_TEST_TIMER="5",
                    MELEE_GAME_DLL=str(dll), MELEE_TEST_CHAT_TRACE="1",
                    MELEE_TEST_SETUP_APPROVAL_DELAY_MS="10000")
    # The local ticket's phrase lists by seat (slippi_net.cpp local_peer_ticket).
    env["MELEE_TEST_CHAT_TICKET"] = json.dumps([[TICKET_PHRASE] + PHRASES[1:], PHRASES])
    env["MELEE_TEST_CHAT_NAMES"] = json.dumps(NAMES)
    scripts = []
    for i, char in enumerate((0, 8)):
        player = out / f"p{i + 1}"
        user = player / "user"
        user.mkdir(parents=True, exist_ok=True)
        settings = player / "settings.ini"
        quick_chat = policy if i == 1 else 0
        old_bindings = OLD_BINDINGS + "\n" if i == 0 else ""
        settings.write_text(f"quickchat {quick_chat}\n{old_bindings}", encoding="ascii")
        flags = ["--load-settings", "--sysgen-data-dir", "sysgen", "--card-dir", "card"]
        if aspect:
            flags += ["--backend", "d3d11", "--window", "960x540" if aspect == "16:9" else "640x480",
                      "--aspect", aspect]
            flags += ["--capture", "chat.ppm", "--capture-every", "30"]
        else:
            flags += ["--headless"]
        env[f"QUAD_SLOT{i}_EXTRA"] = " ".join(flags)
        env[f"QUAD_SLOT{i}_ENV"] = f"MELEE_TEST_CSS_CHAR={char}"
        env[f"QUAD_SLOT{i}_CWD"] = str(player)
        script = player / "script.txt"
        # The approval hold leaves both peers connected on their first CSS. On the rematch,
        # time the chat and ready inputs from game one's start, as in the other Direct pairs.
        direction = "DU" if i == 0 else "DR"
        if unranked:
            env[f"QUAD_SLOT{i}_ENV"] += " MELEE_TEST_UNRANKED_CSS=1"
            css = CONNECT_UNRANKED
        else:
            css = CONNECT_CSS
        if quick_chat:
            css += blocked_presses(550, direction)
        elif not unranked:
            css += choose_message(660, direction)
        if games == 2:
            css += MATCH_RETRACES
            css += blocked_presses(620, direction) if quick_chat else choose_message(620, direction)
            css += "900 START\n906\n960 A\n966\n1040 START\n1046\n1100 A\n1106\n"
        script.write_text(css, encoding="ascii")
        scripts.append(str(script))
    args = ["--slippi-direct", "--engines", str(exe), "--scripts", ",".join(scripts), "--iso", str(iso),
            "--frames", "3800", "--base-port", str(port), "--out", str(out), "--timeout", "130",
            "--stagger", "0.15", "--extra", "--fighters-dir", "none", "--sys-dir",
            str(ROOT / "port/slippi_sys"), "--test-stage", "32"]
    if unranked:
        args += ["--resume", "online"]
    case = f"{mode}-chat{policy}-{aspect.replace(':', 'x') if aspect else 'headless'}"
    print(f"\n{case}", flush=True)
    result = run_direct_pair(args, environ=env, ready=lambda logs: direct_games_done(logs, games))
    if artifacts:
        artifacts.mkdir(parents=True, exist_ok=True)
        for i in (1, 2):
            log_path = out / f"p{i}/port.log"
            if log_path.is_file():
                shutil.copyfile(log_path, artifacts / f"{case}-p{i}.log")
    assert result == 0, case
    rounds = []
    for i in (1, 2):
        log = (out / f"p{i}/port.log").read_text(errors="replace")
        assert f"local peer test: mode.{mode}-local-test" in log, f"P{i} did not enter {mode}"
        phases = log.split("slippi: online game starts")
        assert len(phases) == games + 1, f"P{i} did not start exactly {games} games"
        for game in phases[1:]:
            assert "checksums agree through frame" in game, f"P{i} did not compare checksums in each game"
        player_rounds = []
        for number, pregame in enumerate(phases[:-1], 1):
            _, css, selection = pregame.partition("scene: major 08 minor 00")
            assert css, f"P{i} did not enter character select before game {number}"
            traces = [line for line in selection.splitlines() if "[chat]" in line]
            print(f"P{i} chat before game {number}\n" + "\n".join(traces))
            player_rounds.append(traces)
        assert any("loaded ticket" in line for line in player_rounds[0]), (
            f"P{i} did not load the ticket's phrases on the character select where it connected")
        rounds.append(player_rounds)
        if aspect and artifacts:
            # Both sides are on the connected CSS 80 frames after P2 first pressed the D-pad.
            scene_frame = int(re.search(r"scene: major 08 minor 00 \(frame (\d+)\)", phases[0])[1])
            captures = re.findall(r"^captured (.*\.ppm) \(sim frame (\d+)\)", phases[0], re.M)
            assert captures, f"P{i} did not capture character select"
            picture, _ = min(captures, key=lambda entry: abs(int(entry[1]) - scene_frame - 630))
            shutil.copyfile(out / f"p{i}" / picture, artifacts / f"{case}-p{i}.ppm")
    for number, traces in enumerate(zip(*rounds), 1):
        check_chat(traces, policy, f"{case} before game {number}")


def check_chat(traces, policy, phase):
    p1, p2 = ("\n".join(trace) for trace in traces)
    if policy:
        notice = f"drawn 00b202: {LOCAL_NOTICES[policy]}"
        assert p2.count(notice) == 1, f"P2 did not draw exactly one notice {phase}"
        assert all(notice in line or "loaded ticket" in line for line in traces[1]), phase
        peer_chat = [line.split("[chat] ", 1)[1] for line in traces[0] if "loaded ticket" not in line]
        # Only in Direct does P1 send its own phrase and see the legacy disabled reply.
        expected = [f"sent 88: {TICKET_PHRASE}", f"drawn e54c4c: {NAMES[0]}: {TICKET_PHRASE}",
                    "received 10: Chat disabled", f"drawn 00b202: {NAMES[1]} has chat disabled"] if policy == 2 else []
        assert sorted(peer_chat) == sorted(expected), f"unexpected peer chat {phase}: {peer_chat}"
    else:
        assert not any(" 18: " in line for line in traces[0] + traces[1]), (
            f"P1's Up, Up applied the old chatmessages binding {phase}")
        assert f"received 88: {TICKET_PHRASE}" in p2, f"P2 did not receive P1's ticket phrase {phase}"
        assert f"sent 88: {TICKET_PHRASE}" in p1, f"P1 did not send its ticket phrase {phase}"
        assert "sent 22: lol" in p2 and "received 22: lol" in p1, f"P2's message did not arrive {phase}"
        for i, log in enumerate((p1, p2), 1):
            assert f"drawn e54c4c: {NAMES[0]}: {TICKET_PHRASE}" in log, f"P{i} did not draw P1's message {phase}"
            assert f"drawn 3bbdff: {NAMES[1]}: lol" in log, f"P{i} did not draw P2's message {phase}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--iso", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--port", type=int)
    parser.add_argument("--chat-off", action="store_true", help="P2 disables chat")
    parser.add_argument("--capture", action="store_true", help="capture both players at 30-frame intervals")
    args = parser.parse_args()
    if args.iso:
        os.environ["MELEE_TEST_ISO"] = str(args.iso.resolve())
    disc = require_disc(args.exe)
    if disc is None:
        return 77
    exe, iso, dll = disc
    artifacts = os.environ.get("MU_GAME_ARTIFACTS")
    evidence = Path(artifacts) / "chat-pair" if artifacts else None
    with tempfile.TemporaryDirectory(prefix="mu_chat_pair_") as temp:
        out = (args.out or Path(temp)).resolve()
        port = args.port or port_base()
        if args.chat_off:
            run_pair(exe, iso, dll, out, port, policy=2, aspect="4:3" if args.capture else None, artifacts=evidence)
        else:
            run_pair(exe, iso, dll, out / "enabled", port, aspect="4:3" if args.capture else None, artifacts=evidence)
            aspects = ("4:3", "16:9") if evidence else ("4:3" if args.capture else None,)
            for policy in (2, 1):
                for aspect in aspects:
                    shape = aspect.replace(":", "x") if aspect else "headless"
                    run_pair(exe, iso, dll, out / f"chat-{policy}-{shape}", port, policy=policy,
                             games=1, aspect=aspect, artifacts=evidence)
    print("PASS: Slippi chat draws, local notice rate limit and peer isolation, and checksum agreement")
    return 0


if __name__ == "__main__":
    sys.exit(main())
