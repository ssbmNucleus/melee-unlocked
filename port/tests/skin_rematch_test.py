"""Keep a local and a downloaded view of one red Falcon skin through Direct rematches."""
# SPDX-License-Identifier: GPL-2.0-or-later

import hashlib
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from agent_launch import COVERAGE_TIMEOUT_FACTOR, launch_agent
from companion_texture_diagnostic import read_disc_file
from game_launch import fresh_env, port_base, require_disc, shared_sysgen_dir
from online_quad import direct_games_done, main as run_pair

# The game asks for the red costume as "PlCaRe." in both scenes. Install the disc's red
# costume as a separate skin so the test needs no download and can assert which route
# actually supplied the model, even though the two costumes look the same.
COSTUME = "PlCaRe.dat"
MOD_ID, FILE_ID = 90001, 90002
MIN_GAMES = 2
FRAMES = 4200
TIMEOUT = 150
INPUT = """360 A
368
@scene 8:0
0
80 A
88
{select_skin}300 START
308
410 Z
418
460 START
468
510 A
518
@matchrt
0
60 A
66
100 L
110
"""


def wait_for_site(site, port):
    deadline = time.monotonic() + 10 * COVERAGE_TIMEOUT_FACTOR
    while site.poll() is None and time.monotonic() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return
        except OSError:
            time.sleep(0.1)
    raise SystemExit("FAIL: the loopback skin server did not start")


def check_costumes(out, pair_status):
    logs = [(out / f"p{i}/log.txt").read_text(encoding="utf-8", errors="replace") for i in (1, 2)]
    local, remote = (log.split("slippi: online game starts")[:-1] for log in logs)
    splash = "the VS splash shows port 0 in its own PlCaRe."
    match = "port 0 wears its own PlCaRe."
    # The first approval waits for the skin. Rematches reuse it without a second fetch.
    request = f"opponent skins: port 0: wants mod {MOD_ID} file {FILE_ID} "
    requeues = sum(game.count(request) for game in remote[1:])
    if (pair_status or min(len(local), len(remote)) < MIN_GAMES or requeues
            or any(splash not in game or match not in game for game in local + remote)):
        for i, log in enumerate(logs, 1):
            print(f"P{i}:")
            for line in log.splitlines():
                if re.search(r"costume slots:|opponent skins:|scene: major 08|netplay summary:", line):
                    print(line)
        raise SystemExit(f"FAIL: local/remote games {len(local)}/{len(remote)}, repeated opponent skin jobs {requeues}")
    print(f"PASS: red Falcon kept the skin in {len(local)} local games and {len(remote)} opponent games")


def check(exe):
    found = require_disc(exe)
    if not found:
        return 77
    exe, iso, dll = map(Path, found)
    env = fresh_env("MELEE_TEST_", "QUAD_SLOT", MELEE_AGENT_COPY="1", MELEE_NO_GC_ADAPTER="1",
                    MELEE_GAME_DLL=str(dll), MELEE_ONLINE_TEST_TIMER="5")
    port = port_base(30)
    site_port = port + 2
    env["MELEE_TEST_MOD_BROWSER_API"] = f"http://127.0.0.1:{site_port}/api/public/v1"
    common = ["--no-dialogs", "--no-music", "--fighters-dir", "none",
              "--sys-dir", str(ROOT / "port/slippi_sys")]
    priority = subprocess.BELOW_NORMAL_PRIORITY_CLASS if os.name == "nt" else 0
    # After the short game ends, Start readies the next pick and A confirms the stage.
    rematch = "".join(f"{t} START\n{t + 6}\n{t + 60} A\n{t + 66}\n" for t in range(620, 1500, 140))
    with tempfile.TemporaryDirectory(prefix="mu_skin_rematch_", dir=Path.cwd()) as temp:
        out = Path(temp)
        if " " in temp:
            print("skipped: online_quad.py requires per-player option paths without spaces")
            return 77
        costume = out / COSTUME
        model = read_disc_file(iso, COSTUME)
        costume.write_bytes(model)
        scripts = []
        sysgen = shared_sysgen_dir()
        if sysgen is not None:
            env["MELEE_TEST_SYSGEN_CACHE"] = str(sysgen)
        for i, char in enumerate((0, 8)):
            player = out / f"p{i + 1}"
            player.mkdir()
            settings = player / "settings.ini"
            settings.write_text("startup 0\nvolume 0\ndiscordon 0\nopponentskins 1\n", encoding="ascii")
            extra = ["--settings-path", str(settings), "--load-settings",
                     "--card-dir", str(player / "card"),
                     "--user-dir", str(player / "user")]
            env[f"QUAD_SLOT{i}_CWD"] = str(player)
            env[f"QUAD_SLOT{i}_EXTRA"] = " ".join(extra)
            env[f"QUAD_SLOT{i}_ENV"] = f"MELEE_TEST_CSS_CHAR={char}"
            script = player / "script.txt"
            script.write_text(INPUT.format(select_skin="140 Y\n146\n" if i == 0 else "") + rematch,
                              encoding="ascii")
            scripts.append(str(script))
        with launch_agent(exe, iso.resolve(), out / "p1", timeout=30, cwd=out, env=env,
                          extra=[*common, "--import-cosmetic", str(costume)]) as install:
            status = install.wait()
            assert not install.timed_out and status == 0, (out / "p1/log.txt").read_text(errors="replace")
        digest = hashlib.sha256(model).hexdigest()
        origins = {f"costume-{digest}": {"mod": MOD_ID, "file": FILE_ID, "sha256": digest}}
        (out / "p1/CosmeticMods/nucleus-origins.json").write_text(json.dumps(origins), encoding="ascii")
        pair = ["--slippi-direct",
                "--engines", str(exe), "--scripts", ",".join(scripts), "--iso", str(iso.resolve()),
                "--frames", str(FRAMES), "--base-port", str(port), "--out", str(out),
                "--timeout", str(TIMEOUT), "--stagger", "0.05", "--extra", *common, "--test-stage", "32"]
        standin = [sys.executable, "-B", str(ROOT / "tools/skin_fetch_standin.py"), "--latency-ms", "150", str(site_port),
                   f"{MOD_ID}:{FILE_ID}:{costume}"]
        with (out / "site.log").open("w", encoding="utf-8") as site_log:
            site = subprocess.Popen(standin, cwd=out, stdout=site_log, stderr=subprocess.STDOUT, creationflags=priority)
            try:
                wait_for_site(site, site_port)
                status = run_pair(pair, environ=env, ready=lambda logs: direct_games_done(logs, MIN_GAMES, replays=True))
            finally:
                site.terminate()
                site.wait(timeout=10 * COVERAGE_TIMEOUT_FACTOR)
        check_costumes(out, status)
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: skin_rematch_test.py <melee_source.exe>")
    sys.exit(check(Path(sys.argv[1]).resolve()))
