"""Drive real Direct games and an independent room client, all on loopback."""
from contextlib import ExitStack
from pathlib import Path
import argparse
import csv
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import uuid
from http.client import HTTPConnection
import time

from game_launch import OFFLINE_STUBS, ROOT, fresh_env, port_base, require_disc
from agent_launch import COVERAGE_TIMEOUT_FACTOR, launch_agent, wait_for_log_line
from game_lock import game_lock
import rotation_lobby as room
import rotation_room_standin as hosted_room


def buttons(code, seat, three, http):
    events = [(100, "DD"), (128, "A")]
    if not code:
        events.append((165, "A"))
    else:
        events += [(158, "DD"), (182, "A")]
        at = 204
        alphabet = "0123456789ABCDEFGHIJKLMNOPQRSTVWXYZ" if http else "0123456789"
        base = len(alphabet)
        if http and not three:
            code = code.replace("0", "O", 1).replace("1", "I", 1)
        for i, char in enumerate(code.replace("-", "")):
            digit = alphabet.index(char)
            if i:
                events.append((at, "DR"))
                at += 8
            for _ in range(min(digit, base-digit)):
                events.append((at, "DU" if digit <= base//2 else "DD"))
                at += 8
        events.append((at+8, "A"))
    roster = (1330, 970, 490)[seat]
    # The third client boots after Ben joins. Keep the roster open through that startup.
    extra = 135 * (COVERAGE_TIMEOUT_FACTOR - 1) if three else 0
    events += [(roster, "Y"), (roster+135+extra, "B")]
    events += [(f+extra, "START") for f in range(roster+210, 9600, 60)]
    def presses(steps):
        return "".join(f"{frame} {key}\n{frame+3}\n" for frame, key in steps)
    script = "0\n" + presses(events) + "@scene 8:0\n0\n"
    script += presses((f, "A" if f % 80 == 0 else "START") for f in range(80, 9600, 40))
    script += "@match\n0\n"
    if seat == 0:
        script += presses((f, "B") for f in range(165, 600, 35))
    else:
        script += "320 sx=127\n"
    # The match frame remains at the last VS frame on return to Main.
    # Keep menu presses on retraces, as for the Direct rematch fixture.
    # The player waiting through a set needs input until the next promotion.
    def menu(start):
        return presses((f, "A" if f % 80 == 0 else "START") for f in range(start, 9600 if three else 3000, 40))
    script += "@matchrt\n" + menu(840)
    if three and seat == 0:
        # After game four, change the second row before readying again.
        script += "@matchrt 4\n830\n" + presses([(945, "DD"), (965, "DR")])
        script += menu(1000)
    if three and seat != 1:
        # After the set Ana and Cal stand still through time, then Cal pauses and quits.
        tie = 7 if seat == 0 else 3
        script += f"@matchrt {tie}\n0\n" + menu(900) + f"@matchrt {tie+1}\n0\n"
        if seat == 2:
            script += presses([(315, "START"), (365, "L R A START")])
    if http and not three:
        # Pause the fourth game and leave both controllers neutral indefinitely.
        script += "@matchrt 4\n0\n" + (presses([(315, "START")]) if not seat else "")
    return script


def watch(port, code, capture=None):
    """A room-only member for the two-game machine limit. Take a turn in the
    ring, sit out and rejoin the line. Leave on the third promotion."""
    with socket.create_connection(("127.0.0.1", port), timeout=55 * COVERAGE_TIMEOUT_FACTOR) as sock:
        def act(op, number):
            sock.sendall(room.REQUEST.pack(op, 0, int(code), number, 0, 0, 0, 0))
        sock.sendall(room.HELLO.pack(b"ROT2", b"3.7.0", port+3, b"Cal"))
        act(room.JOIN, 0)
        with ExitStack() as stack:
            reader = stack.enter_context(sock.makefile("rb"))
            dump = stack.enter_context(Path(capture).open("wb", buffering=0)) if capture else None
            finished = 0
            scores = set()
            while True:
                packet = reader.read(room.SIZE)
                if dump:
                    dump.write(packet)
                state = room.STATE.unpack_from(packet)
                _, rev, number, phase, count, end, me = state[:7]
                members = [room.MEMBER.unpack_from(packet, room.STATE.size + i*room.MEMBER.size)
                           for i in range(count)]
                names = [m[0].rstrip(b"\0").decode() for m in members]
                print(rev, number, phase, end, me, names, state[13:17], flush=True)
                assert count == 3 and names[me] == "Cal"
                if phase == room.PLAY:
                    assert names == ["Ana", "Ben", "Cal"] and end == 3
                    scores.add(state[13:17])
                elif phase == room.IDLE and me == 1 and state[12] & 1:
                    # The winner has returned to the room and pressed Start.
                    finished += 1
                    assert names == ["Ana", "Cal", "Ben"] and state[-2] == 1
                    assert members[0][3:] == (finished, finished)
                    assert any(s[3] for s in scores) and any(s[1] < 4 for s in scores), scores
                    print("rotated in", finished, flush=True)
                    scores.clear()
                    if finished == 3:
                        return
                    act(room.WATCH, number)
                elif phase == room.IDLE and me == 2 and end == 2:
                    act(room.LINE, number)


def observe(port, invite, version):
    # Only this HTTP member sits out and rejoins. No peer process or ticket.
    conn = HTTPConnection("127.0.0.1", port, timeout=5 * COVERAGE_TIMEOUT_FACTOR)
    headers = {"Content-Type": "application/json"}
    root = "/api/rooms/"
    def call(path, body, method="POST"):
        conn.request(method, root+path, json.dumps(body), headers)
        response = conn.getresponse()
        assert response.status in (200, 201), response.status
        return json.loads(response.read())
    seat = call("join", dict(invite=invite, name="Cal", request_id=str(uuid.uuid4()), version=version,
                             build="retail", connect_code="CAL#123"))
    headers["Authorization"] = "Bearer "+seat["token"]
    root += seat["id"]+"/"
    state = seat["state"]
    a, b, c = state["line"]
    assert c == seat["member_id"]
    seq = 0
    for game in range(1, 4):
        playing = False
        while True:
            assert all("connect_code" not in m for m in state["members"])
            if state["phase"] == "playing":
                assert state["line"] == [a,b,c] and set(state["started"]) == {a,b}
                assert set(state["score"]) == {0} and "stocks" not in state and "percent" not in state
                playing = True
            if state["pair"] == [a,c] and a in state["ready"]:
                assert playing and state["recent"][0]["winner"] == a
                assert state["members"][0]["wins"] == state["members"][0]["streak"] == game
                if game == 3:
                    call("seat", dict(seq=seq+1), "DELETE")
                    conn.close()
                    return game
                for action in ("sit_out", "rejoin"):
                    seq += 1
                    state = call("action", dict(seq=seq, round=state["round"], pair=state["pair"], op=action))["state"]
                assert state["line"] == [a,b,c]
                break
            time.sleep(.1)
            state = call("poll", dict(revision=state["revision"])).get("state", state)


def check_three(logs, runs, http=False):
    # A rule edit can advance the room round without starting a game.
    games = {}
    pickers = {}
    for player, log in enumerate(logs):
        with (runs[player].run_dir / "input.csv").open(newline="") as stream:
            pads = [(int(r["retrace"]), int(r["buttons"], 16)) for r in csv.DictReader(stream) if r["port"] == "1"]
        assert re.search(r"phase 0 me \d end 3 room Ana Cal Ben\s+"
                         r".*rotation: best of 3, 0-0, leader wins 5", log)
        assert "Direct pause " + ("off" if player == 1 else "on") in log
        for notice, order in (("Tie: replay", "Ana Cal Ben"), ("Cal left: Ana wins", "Ana Ben Cal")):
            assert re.search(fr"rotation: {notice}\s+.*phase 0 me \d end 3 room {order}\s+"
                             r".*rotation: best of 3, 0-0, leader wins 5", log), (player, notice)
        for ticket in log.split("rotation: Direct round " if http else "match id mode.direct-rotation-")[1:]:
            number = int(ticket.splitlines()[0])
            if "scene: major 08 minor 01" in ticket:
                pickers.setdefault(number, []).append(player)
            # The countdown through GO must be neutral even when a menu press would miss the pause window.
            first, last = (int(re.search(fr"online frame {f} wall .*? retrace (\d+)", ticket)[1]) for f in (30, 150))
            assert {buttons for rt, buttons in pads if first <= rt <= last} == {0}, (player, number)
            setup, = re.findall(r"setup hash (\w+): every peer that checks agrees", ticket)
            checks = re.findall(r"checksums agree through frame (\d+) \(([1-9]\d*) compared, 0 mismatched\)", ticket)
            if "rotation: LRAS port 1" in ticket:
                # Paused LRAS leaves immediately, with no post-game frames for a Direct report.
                frames, = re.findall(r"netplay summary: mode direct frames (\d+).*result quit", ticket)
                assert checks and 365 <= int(checks[-1][0]) <= int(frames), (number, player, checks[-1:])
            else:
                frames, = re.findall(r"game report: mode 2, (\d+) frames", ticket)
                assert checks and int(checks[-1][0]) >= int(frames), (number, player, checks[-1:])
            games.setdefault(number, []).append((player, setup, frames))
    assert len(games) == 8, games
    tie, quit_game = list(games.values())[-2:]
    assert int(quit_game[0][2]) < int(tie[0][2])
    for i, (number, pair) in enumerate(games.items()):
        opponent = (1, 2, 1, 2, 1, 1, 2, 2)[i]
        assert [p[0] for p in pair] == [0, opponent] and pair[0][1:] == pair[1][1:], pair
        # Ben loses game five and gets stage select for the rest of that set.
        if i < 7:
            assert pickers[number] == [1 if i == 5 else 0], (number, pickers)
        waiting = logs[3-opponent]
        order = "Ana Ben Cal" if opponent == 1 else "Ana Cal Ben"
        length, series, wins = (1, 0, i) if i < 4 else (3, i-4, 4) if i < 6 else (3, 0, 5)
        assert re.search(fr"round {number} phase 2 me 2 end 3 room {order}\s+"
                         fr".*rotation: best of {length}, {series}-0, leader wins {wins}", waiting), number
        if http:
            assert "rotation: live" not in waiting
            print(f"Game {i+1}: {order}, best of {length} {series}-0, setup {pair[0][1]}, {pair[0][2]} frames")
            continue
        scores = re.findall(fr"rotation: live {number} x4\s+0% vs x(\d+)\s+(\d+)%", waiting)
        assert scores and scores[0] == ("4", "0"), scores
        if i < 6:
            assert any(int(d) for _, d in scores) and int(scores[-1][0]) < 4, scores
        else:
            assert set(scores) == {("4", "0")}, scores
        print(f"Game {i+1}: {order}, best of {length} {series}-0, waiting screen {list(dict.fromkeys(scores))}")


def play(exe, iso, dll, out, port, capture=False, three=False, http=False):
    if three and ROOT.parent != Path.home()/"projects/meleeunlocked/laptop-tests":
        raise RuntimeError("--three requires the laptop test lane")
    env = fresh_env("MELEE_TEST_", "MELEE_ONLINE_", **OFFLINE_STUBS, MELEE_AGENT_COPY="1",
                    MELEE_GAME_DLL=str(dll), MELEE_NO_GC_ADAPTER="1", MELEE_ONLINE_TEST_TIMER="9")
    names = ["Ana", "Ben", "Cal"]
    runs = []
    def launch(i, code="", reset=False):
        name = "Reset" if reset else names[i]
        d = out/name
        user = d/"user"
        user.mkdir(parents=True)
        if not http:  # HTTP fixtures synthesize identities from loopback ports under the agent lock.
            (user/"user.json").write_text(json.dumps(dict(displayName=name, uid=name.ljust(28, "0"),
                playKey="fixture-only", connectCode=f"{name.upper()}#{101+i}", latestVersion="")))
        # Ben opts out. Ana and Cal use Direct's normal pause setting.
        settings = f"rotationhosted 1\nrotationurl http://127.0.0.1:{port}/api/rooms\n" if http else f"rotationport {port}\n"
        (d/"settings.ini").write_text(settings + "discordon 0\n" +
                                      ("directpause 0\n" if (i == 1 if three else not http) else ""))
        script = buttons(code, i, three, http)
        if reset:
            # Boot in Online, create, wait for an idle poll, reset to Main,
            # then choose 1-P > Online > Rotation again.
            keys = [(100, "DD"), (128, "A"), (165, "A"), (990, "L R START"),
                    (1110, "A"), (1170, "DD"), (1200, "DD"), (1230, "A"), (1290, "DD"), (1320, "A")]
            script = "0\n" + "".join(f"{f} {key}\n{f+3}\n" for f, key in keys)
        (d/"input.txt").write_text(script)
        flags = ["--frames", "16200" if three else "10800", "--card-dir", str(d/"card"), "--replay-dir", str(d/"replays"),
                 "--load-settings", "--time-base", "1", "--script", str(d/"input.txt"), "--fighters-dir", "none",
                 "--local-peer", f"0:{port+1+i}:127.0.0.1:1", "--aspect", "4:3"]
        if three:
            flags += ["--input-log", str(d/"input.csv")]
        if three and i == 2:
            flags += ["--backend", "d3d11", "--capture", str(d/"waiting.ppm"), "--capture-frame", "1715"]
        elif capture:
            flags += ["--backend", "d3d11", "--capture", str(d/"shot.ppm"), "--capture-every", "120"]
        else:
            flags += ["--headless"]
        proc = stack.enter_context(launch_agent(exe, iso, d, timeout=270 if three else 195, extra=flags, cwd=d,
            env=dict(env, MELEE_TEST_ROTATION_NAME=name, MELEE_TEST_CSS_CHAR=str((2, 9, 20)[i])),
            finish_on_request=True))
        print(f"{name} PID {proc.process.pid}", flush=True)
        if not reset:
            runs.append(proc)
        return proc

    with ExitStack() as stack:
        stack.enter_context(game_lock(f"rotation on {port}"))
        out.mkdir(exist_ok=True, parents=True)
        def start(log, *args):
            stream = stack.enter_context((out/log).open("wb"))
            proc = stack.enter_context(subprocess.Popen([sys.executable, "-B", *map(str, args)],
                stdout=stream, stderr=subprocess.STDOUT, creationflags=(
                    subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if os.name=="nt" else 0)))
            stack.callback(proc.terminate)
            return proc
        if http:
            # Deterministic fixture invite keeps gamepad input inside the roster window.
            server = stack.enter_context(hosted_room.make_server(port))
            code = "00001-00002"
            server.app.initial_invite = lambda member: code
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            stack.callback(thread.join)
            stack.callback(server.shutdown)
            if not three:
                # Run the production polling schedule against the real limiter.
                reset = launch(0, reset=True)
                assert wait_for_log_line(reset.log_path, "room Reset", 25, process=reset.process)
                with server.app.lock:
                    old, = server.app.rooms.values()
                    seat, = old.seats.values()
                    joined = seat.seen
                until = time.monotonic() + 35 * COVERAGE_TIMEOUT_FACTOR
                while reset.log_path.read_text(errors="replace").count("rotation: create or enter code") < 2:
                    assert time.monotonic() < until and reset.process.poll() is None, reset.log_path
                    time.sleep(.1)
                assert not server.app.rooms
                reset.finish_file.touch()
                assert reset.wait() == 0 and not reset.timed_out
                assert 10 <= seat.seen - joined < 13, seat.seen - joined
                print("Idle poll with limits, L+R+Start, Leave and reopened Rotation passed", flush=True)
            server.app.rate_limits = False
            env["MELEE_TEST_ROTATION_FAST"] = "1"
            clock = [1700000000]
            server.app.clock = lambda: clock[0]
            ana = launch(0)
            assert wait_for_log_line(ana.log_path, "room Ana", 25, process=ana.process), ana.log_path
        else:
            server = start("server.log", ROOT/"tools/rotation_lobby.py", port)
            assert wait_for_log_line(out/"server.log", "listening", 8, process=server)
            ana = launch(0)
            assert wait_for_log_line(ana.log_path, "rotation: code", 25, process=ana.process), ana.log_path
            code = re.search(r"rotation: code (\d+)", ana.log_path.read_text(errors="replace"))[1]
        ben = launch(1, code)
        assert wait_for_log_line(ben.log_path, "room Ana Ben", 25, process=ben.process), ben.log_path
        if three:
            launch(2, code)
        elif http:
            from concurrent.futures import Future
            viewer = Future()
            def watch_http():
                try:
                    viewer.set_result(observe(port, code, (ROOT/"VERSION").read_text().strip()))
                except Exception as exc:
                    viewer.set_exception(exc)
            threading.Thread(target=watch_http, daemon=True).start()
        else:
            viewer = start("Cal.log", Path(__file__).resolve(), "--watch", port, code,
                           out/"Cal.bin" if capture else "")
        deadline = time.monotonic() + (235 if three else 155) * COVERAGE_TIMEOUT_FACTOR
        departed = False
        while time.monotonic() < deadline:
            logs = [r.log_path.read_text(errors="replace") if r.log_path.exists() else "" for r in runs]
            if any(r.process.poll() is not None for r in runs) or any("DESYNC" in log for log in logs):
                raise AssertionError(out)
            if three and all("Cal left: Ana wins" in log for log in logs):
                break
            if http and not three:
                if viewer.done():
                    assert viewer.result() == 3
                    departed = True
            elif not three and viewer.poll() is not None:
                assert viewer.returncode == 0, out/"Cal.log"
                departed = True
            if departed and all(re.search(r"room Ana Ben\r?\n.*online: match starts.*checksums agree",
                                             log.rsplit("room Ana Ben Cal", 1)[-1], re.S) for log in logs[:2]):
                if not http:
                    break
                if all("rotation: No contest: replay" in log for log in logs):
                    assert clock[0] == 1700001200
                    break
                # Step the service clock only after both seats have checked in.
                # This crosses 20 minutes of play without expiring either lease.
                if all("online frame 300 " in log.rsplit("online: match starts", 1)[1] for log in logs):
                    with server.app.lock:
                        game, = server.app.rooms.values()
                        if game.phase == "playing" and all(s.seen == clock[0] for s in game.seats.values()):
                            clock[0] += 60
            time.sleep(.2)
        else:
            raise AssertionError(f"room stalled: {out}")
        for run in runs:
            if run.process.poll() is None:
                run.finish_file.touch()
        for run in runs:
            assert run.wait() == 0 and not run.timed_out
        logs = [r.log_path.read_text(errors="replace") for r in runs]
        for i, text in enumerate(logs):
            assert "DESYNC" not in text and "roster Ana Ben Cal" in text
            assert "no matching hash" not in text and not re.search(r"[1-9]\d* mismatched", text)
            if http:
                assert code not in text and "TEST#" not in text and "room Ana Ben Cal" in text
                assert "rotation: live" not in text and "STUN" not in text and "mm service:" not in text
                assert "agent: skipping Slippi Launcher search and server refresh" in text
                assert text.count("room Direct search") == ((6,3,3)[i] if three else 4)
                assert not (runs[i].run_dir/"user/direct-codes.json").exists()
                if three:
                    assert text.count("rotation: verifying rematch") == (2,1,1)[i]
            else:
                assert re.search(r"rotation: code "+code+r" .*room Ana Ben Cal", text)
            games = text.split("online: match starts")[1:]
            finished = 0
            for j, game in enumerate(games):
                assert "checksums agree through frame" in game and "0 mismatched" in game
                if three and i != 1 and j == len(games)-1:
                    assert game.count("rotation: LRAS port 1") == 1 and "result quit" in game
                    finished += 1
                elif http and not three and j == 3:
                    assert "rotation: paused round expired" in game and "rotation: LRAS port" not in game
                    assert "online: disconnected at frame" not in game
                    assert "rotation: No contest: replay" in game and "leader wins 3" in game
                elif "online: game report sent" in game:
                    assert game.count("online: game report sent") == 1
                    if http and not three:
                        frames, = re.findall(r"game report: mode 2, (\d+) frames", game)
                        assert int(re.findall(r"checksums agree through frame (\d+)", game)[-1]) >= int(frames)
                    if three and i != 1 and j == len(games)-2:
                        assert "winner -1, end 1, lras -1" in game, re.findall(r"game report.*", game)
                    else:
                        assert "online: game report sent: game 1, winner 0," in game, re.findall(r"game report.*", game)
                    finished += 1
            print(names[i], len(games), "starts,", finished, "finishes", flush=True)
            assert text.count("every peer that checks agrees") == len(games)
            if not i:
                assert text.count("scene: major 08 minor 01") >= 4
            if three:
                assert finished == len(games) == (8, 4, 4)[i]
            else:
                assert finished == 3 and len(games) == 4
                assert "room Ana Cal Ben" in text
        if three:
            check_three(logs, runs, http)
            assert (out/"Cal/waiting.ppm").stat().st_size > 0
        elif http:
            hashes = [re.findall(r"setup hash (\w+): every peer that checks agrees", log) for log in logs]
            assert len(hashes[0]) == 4 and hashes[0] == hashes[1]
        else:
            assert "rotated in 3" in (out/"Cal.log").read_text()
        print("PASS", flush=True)


if __name__ == "__main__":
    if sys.argv[1] == "--watch":
        watch(int(sys.argv[2]), sys.argv[3], sys.argv[4])
    else:
        parser = argparse.ArgumentParser()
        parser.add_argument("exe")
        parser.add_argument("--out", type=Path)
        parser.add_argument("--capture", action="store_true")
        parser.add_argument("--http", action="store_true")
        parser.add_argument("--three", action="store_true")
        args = parser.parse_args()
        files = require_disc(args.exe)
        if not files:
            sys.exit(77)
        with tempfile.TemporaryDirectory() as tmp:
            out = args.out or Path(tmp)
            if (args.http or args.three) and os.environ.get("MU_GAME_ARTIFACTS"):
                out = Path(os.environ["MU_GAME_ARTIFACTS"]) / ("rooms-three" if args.three else "rooms-pair")
            play(*files, out, port_base(), args.capture, args.three, args.http)
