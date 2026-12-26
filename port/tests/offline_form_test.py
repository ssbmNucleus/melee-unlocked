"""Exercise the offline Zelda/Sheik switch through pads, match starts and playback."""
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
import re
import shlex
import shutil
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from agent_launch import launch_agent
from companion_texture_diagnostic import read_disc_file
from game_launch import fresh_env, port_base, require_disc, shared_sysgen_dir
from online_quad import direct_games_done, main as run_pair
from replay_compare import parse_slp

ZELDA, SHEIK, FIGHTER_SHEIK = 18, 19, 7
VS_BOOT = "community_codes 2000000\n"  # Boot to VS Character Select (skips title/main menu)
VS = "0 p=2\n@scene 2:0\n0\n0 p=2\n"
LOCK_BOTH = "90 A\n90 p=2 A\n96\n96 p=2\n"
PLAY = "450 START\n456\n540 sy=127\n551\n555 sx=-127\n557\n590 A\n"


class Games:
    def __init__(self, exe, dll, iso, root):
        self.exe, self.dll, self.iso, self.root = exe, dll, iso, root
        self.port = port_base(70)

    def run(self, name, *, script=None, frames=1800, settings="", env=None, args=(), fast=True):
        run = self.root / name
        run.mkdir(parents=True, exist_ok=True)
        ini, script_path = run / "settings.ini", run / "input.txt"
        ini.write_text("discordon 0\n" + settings, encoding="ascii")
        log = run / "port.log"
        sysgen = shared_sysgen_dir(run / "sysgen")
        extra = ["--load-settings", "--sys-dir", str(ROOT / "port/slippi_sys"),
                 "--sysgen-data-dir", str(sysgen), "--card-dir", str(run / "card"),
                 "--replay-dir", str(run / "replays"), "--fighters-dir", "none", "--frames", str(frames), *args]
        if script is not None:
            script_path.write_text(script, encoding="ascii")
            extra += ["--script", str(script_path)]
        if fast:
            extra.append("--fast")
        extra.append("--headless")
        game_env = fresh_env(MELEE_AGENT_COPY="1", MELEE_GAME_DLL=str(self.dll), MELEE_NO_GC_ADAPTER="1",
                             MELEE_TEST_MM_HOST=f"127.0.0.1:{self.port}",
                             MELEE_TEST_MOD_BROWSER_API=f"http://127.0.0.1:{self.port + 1}/api/public/v1",
                             MELEE_TEST_LOBBY_API=f"http://127.0.0.1:{self.port + 2}", **(env or {}))
        with launch_agent(self.exe, self.iso, run, timeout=100, env=game_env, cwd=run, extra=extra) as game:
            status = game.wait()
            assert not game.timed_out and status == 0, f"{name} exited {status}: {(run / 'log.txt').read_text(errors='replace')[-2000:]}"
        return log.read_text(encoding="utf-8", errors="replace")

    def install(self, name, costume):
        run = self.root / f"{name}-import"
        run.mkdir(parents=True)
        model = run / costume
        model.write_bytes(read_disc_file(self.iso, costume))
        self.run(f"{name}-import", frames=1, args=("--import-cosmetic", str(model)))
        destination = self.root / name / "CosmeticMods"
        destination.parent.mkdir(parents=True)
        shutil.copytree(run / "CosmeticMods", destination)

    def replay(self, name):
        paths = list((self.root / name / "replays").rglob("*.slp"))
        assert len(paths) == 1, f"{name}: expected one replay, found {len(paths)}"
        return paths[0]


def first_fighter(post, port=0):
    return next(players[(port, 0)]["char"] for _, players in sorted(post.items()) if (port, 0) in players)


PLAY_FAST = "210 START\n216\n300 sy=127\n311\n315 sx=-127\n317\n350 A\n"


def replay_check(games, name, selector, held_a):
    script = VS + LOCK_BOTH + ("160 A\n166\n" if selector else "") + PLAY_FAST
    if not held_a:
        script += "356\n"
    games.run(name, script=script, frames=560, settings=VS_BOOT, args=("--record-native",),
              env={"MELEE_TEST_CSS_CHAR": "18,18", "MELEE_TEST_CSS_HAND": "-22.4,-2,140;-8,-8,200"})
    replay = games.replay(name)
    start, post, _ = parse_slp(replay)
    assert first_fighter(post) == FIGHTER_SHEIK, f"{name}: match did not start as Sheik"
    viewed = f"{name}-playback"
    games.run(viewed, args=("--replay", str(replay)), env={"MELEE_REPLAY_SAVE_WATCHED": "1"})
    _, playback, _ = parse_slp(games.replay(viewed))
    assert (start[5 + 0x60], first_fighter(playback)) == (SHEIK, FIGHTER_SHEIK), (
        f"{name}: Game Start recorded {start[5 + 0x60]}, playback spawned {first_fighter(playback)}"
    )


def squad_check(games, first):
    name = "squad-first" if first else "squad-later"
    mate, coin = (9, ZELDA) if first else (ZELDA, 2)
    script = VS + LOCK_BOTH
    if first:
        script += "150 A\n156\n"
    script += "210 Z\n216\n250 A\n256\n275 Z\n281\n"
    if not first:
        script += "330 A\n336\n"
    script += PLAY + "596\n@match\n60 sx=-127\n"
    log = games.run(name, script=script, frames=900 if first else 1300, settings=VS_BOOT, env={
        "MELEE_TEST_CSS_CHAR": f"{coin},8",
        "MELEE_TEST_CSS_HAND": "-22.4,-2,135;-10,17,195;-22.4,-2,300;-8,-8,355",
        "MELEE_TEST_SQUAD_HAND": f"252:1:c{mate}",
    })
    assert f"squad: P1 token 2 put down on {mate}:" in log, f"{name}: token was never placed"
    expected = r"squad: P1 19:\d+ 9:" if first else r"squad: P1 2:\d+ 19:"
    assert re.search(expected, log), f"{name}: the lineup lost Sheik"
    if not first:
        assert "squad: swap P1 -> 19:" in log, f"{name}: Sheik never swapped in"


def squad_repeat_check(games):
    script = VS + LOCK_BOTH + (
        "210 Z\n216\n250 A\n256\n275 Z\n281\n330 A\n336\n"
        "390 Z\n396\n450 A\n456\n475 Z\n481\n"
    )
    log = games.run("squad-repeat", script=script, frames=600, settings=VS_BOOT, env={
        "MELEE_TEST_CSS_CHAR": "2,8",
        "MELEE_TEST_CSS_HAND": "-22.4,-2,135;-10,17,195;-22.4,-2,300;-10,17,370;12.9,10.5,430",
        "MELEE_TEST_SQUAD_HAND": f"252:1:c{ZELDA}",
    })
    assert f"squad: P1 lineup 2:0,{ZELDA}:0\n" in log, "the first token did not pick Zelda"
    assert f"squad: P1 lineup 2:0,{SHEIK}:0\n" in log, "the first token did not switch to Sheik"
    assert f"squad: P1 lineup 2:0,{SHEIK}:0,{ZELDA}:1\n" in log, (
        "the repeated tile did not keep Sheik at color 0 and give Zelda the next color (1)"
    )


def teams_check(games):
    games.install("teams", "PlSkRe.dat")
    script = VS + LOCK_BOTH + (
        "140 A\n146\n210 A\n216\n290 X\n296\n390 A\n396\n460 A\n466\n"
    )
    # Switching forms cancels a pending skin pick. Give the worker the real interval between presses.
    log = games.run("teams", script=script, frames=600, settings=VS_BOOT, fast=False, env={
        "MELEE_TEST_CSS_CHAR": "18,8",
        "MELEE_TEST_CSS_HAND": "-26,24,120;-22.4,-2,185;-8,-8,245;-26.4,-2,365;-22.4,-2,430",
    })
    assert "door 0 wears fighter 19's skin 1" in log, "Teams: the skin was never equipped"
    restored = re.findall(r"\[css-form\] port 1: SHEIK, color (\d+), skin (\d+)", log)
    assert len(restored) == 2 and restored[-1][1] == "1", f"Teams: restored picks were {restored}"


def cpu_check(games, training):
    if training:
        name = "training"
        script = (
            "150 B\n156\n260 B\n266\n410 A\n416\n480 DD\n486\n520 DD\n526\n"
            "560 DD\n566\n600 DD\n606\n660 A\n666\n840 A\n846\n1040 A\n1046\n"
            "1250 A\n1256\n1350 A\n1356\n"
        )
        env = {"MELEE_TEST_CSS_CHAR": "7",
               "MELEE_TEST_CSS_HAND": "-13.9,16.5,0;-24.8,12.6,300;11.4,11.5,450;21.2,-2,650"}
    else:
        name = "vs-cpu"
        script = VS + LOCK_BOTH + "240 A\n246\n390 A\n396\n"
        env = {"MELEE_TEST_CSS_CHAR": "7,18", "MELEE_TEST_CSS_HAND": "-16.4,-2.2,200;-7,-2,340"}
    log = games.run(name, script=script, frames=1500 if training else 540,
                    settings="" if training else VS_BOOT, env=env)
    assert re.search(r'"p2":\{"kind":"CPU","fighter":19,"name":"Sheik","locked":true', log), (
        f"{name}: the human hand did not switch the CPU's placed token to Sheik"
    )


def codes_check(games):
    log = games.run("codes", script=VS + LOCK_BOTH + "160 A\n166\n250 A\n256\n", frames=400,
                    settings=VS_BOOT, args=("--pc-settings",), env={
                        "MELEE_TEST_CSS_CHAR": "18,8",
                        "MELEE_TEST_CSS_HAND": "-22.4,-2,135;16.4,24,220",
                    })
    assert log.count("[css-form] port 1: SHEIK") == 1, "the switch did not take exactly one press"
    assert log.count("[options] Codes menu open") == 1, "Codes did not take exactly one press"
    assert log.index("[css-form] port 1: SHEIK") < log.index("[options] Codes menu open"), (
        "the selector opened Codes"
    )
    assert "[css-form] port 1: ZELDA" not in log, "the Codes press changed the form"


DIRECT_LOCK = '"major":8,"minor":0,"p1":{"kind":"HMN","fighter":19,"name":"Sheik","locked":true'


def direct_returned(log):
    _, _, offline = log.partition("scene: major 02 minor 00")
    _, entered, _ = offline.partition("scene: major 08 minor 00")
    return bool(entered) and DIRECT_LOCK in offline


def direct_check(games):
    games.install("direct/p1", "PlSkNr.dat")
    out = games.root / "direct"
    history = (
        "150 A\n156\n@scene 8:0\n0\n110 A\n116\n300 START\n306\n410 Z\n416\n460 START\n466\n510 A\n516\n"
    )
    # Save Sheik by playing one real Direct match, then equip the offline skin
    # and reopen Direct. The second visit should load the prior retail pick.
    revisit = (
        "1470 Z\n1540\n1610 B\n1670\n1730 B\n1736\n1830 B\n1836\n1950 DD\n1956\n2020 A\n2026\n2110 A\n2116\n"
        "2220 A\n2226\n2340 A\n2346\n2460 Y\n2466\n"
        "2580 B\n2640\n2730 B\n2736\n2800 DU\n2806\n2870 A\n2876\n"
        "2940 DD\n2946\n3000 DD\n3006\n3070 A\n3076\n3160 A\n3166\n"
    )
    args = ["--slippi-direct",
            "--engines", str(games.exe), "--iso", str(games.iso), "--out", str(out),
            "--base-port", str(games.port + 4), "--frames", "3420", "--stagger", "0.05", "--timeout", "100"]
    env = fresh_env("MELEE_TEST_", "QUAD_SLOT", MELEE_AGENT_COPY="1", MELEE_GAME_DLL=str(games.dll),
                    MELEE_ONLINE_TEST_TIMER="5")
    sysgen = shared_sysgen_dir()
    if sysgen is not None:
        env["MELEE_TEST_SYSGEN_CACHE"] = str(sysgen)
    scripts = []
    for player, hand in ((1, "11.4,11.5,0;-22.4,-2,180;-8,-8,260"), (2, "-25,12.6,0")):
        run = out / f"p{player}"
        run.mkdir(parents=True, exist_ok=True)
        settings, script = run / "settings.ini", run / "input.txt"
        settings.write_text("discordon 0\n", encoding="ascii")
        script.write_text(history + (revisit if player == 1 else ""), encoding="ascii")
        scripts.append(str(script))
        env[f"QUAD_SLOT{player - 1}_CWD"] = str(run)
        env[f"QUAD_SLOT{player - 1}_ENV"] = f"MELEE_TEST_CSS_HAND={hand}"
        player_args = ["--user-dir", run / "user", "--settings-path", settings,
                       "--card-dir", run / "card"]
        args += [f"--extra-p{player}", shlex.join(map(str, player_args))]
    args += ["--scripts", ",".join(scripts), "--extra", "--no-dialogs", "--headless", "--no-music",
             "--sys-dir", str(ROOT / "port/slippi_sys"), "--fighters-dir", "none", "--test-stage", "32"]
    with (out / "pair.txt").open("w", encoding="utf-8") as output:
        with redirect_stdout(output), redirect_stderr(output):
            status = run_pair(args, environ=env, ready=lambda logs: direct_games_done(logs, 1)
                              and direct_returned(logs[0]))
    assert status == 0, (out / "pair.txt").read_text(encoding="utf-8")

    log = (out / "p1/port.log").read_text(encoding="utf-8", errors="replace")
    before, _, offline = log.partition("scene: major 02 minor 00")
    assert "slippi: online game starts" in before, "Direct: the first match never started"
    offline = offline.partition("scene: major 08 minor 00")[0]
    assert "door 0 wears fighter 19's skin 1" in offline, "Direct: offline Sheik never equipped the test skin"
    # The rebuilt door can send its pick during scene entry, before the scene's
    # first presented frame and its scene log. Check both sides of that boundary.
    assert direct_returned(log), "Direct: did not return to the saved Sheik pick"
    second_visit = log[log.index("slippi CSS: exit mode 2 request 2"):]
    assert not re.search(r"costume slots: online pick: costume-", second_visit), "Direct received the offline skin"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="keep the scripts, logs and recordings")
    parser.add_argument("--case", action="append", choices=CASES)
    args = parser.parse_args()
    found = require_disc(args.exe)
    if not found:
        return 77
    exe, iso, dll = map(Path, found)
    failed = False
    with tempfile.TemporaryDirectory(prefix="mu_offline_form_") as scratch:
        games = Games(exe, dll, iso.resolve(), args.out.resolve() if args.out else Path(scratch))
        for case in args.case or CASES:
            try:
                CASES[case](games)
                print(f"PASS {case}", flush=True)
            except (AssertionError, ValueError, StopIteration, OSError) as error:
                print(f"FAIL {case}: {error}", flush=True)
                failed = True
    return int(failed)


CASES = {
    "replay-released": lambda games: replay_check(games, "replay-released", True, False),
    "replay-held": lambda games: replay_check(games, "replay-held", True, True),
    "retail-hold-a": lambda games: replay_check(games, "retail-hold-a", False, True),
    "squad-first": lambda games: squad_check(games, True),
    "squad-later": lambda games: squad_check(games, False),
    "squad-repeat": squad_repeat_check,
    "teams": teams_check,
    "training": lambda games: cpu_check(games, True),
    "vs-cpu": lambda games: cpu_check(games, False),
    "codes": codes_check,
    "direct": direct_check,
}

if __name__ == "__main__":
    raise SystemExit(main())
