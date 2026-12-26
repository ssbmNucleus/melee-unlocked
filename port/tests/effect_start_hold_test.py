"""Direct through character select: a late website laser must wait for the rematch."""
# SPDX-License-Identifier: GPL-2.0-or-later

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from effect_peer_test import draws, fixtures, stage, wait_for_site
from game_launch import OFFLINE_STUBS, ROOT, SKIP, fresh_env, port_base, require_disc
from online_quad import direct_games_done, main as run_pair
from slippi_chat_pair_test import CONNECT


def play(exe, iso, dll, root, artifacts, parts, files, origins, latency, expected):
    folder = root / str(latency)
    port = port_base(4)
    env = fresh_env("MELEE_TEST_", "SLIPPI_", "QUAD_SLOT", **OFFLINE_STUBS, MELEE_GAME_DLL=str(dll),
                    MELEE_TEST_CSS_CHAR="2", MELEE_TEST_TRACE_EFFECT_PICKS="1", MELEE_ONLINE_TEST_TIMER="5")
    env["MELEE_TEST_MOD_BROWSER_API"] = f"http://127.0.0.1:{port}/api/public/v1"
    # P2's own laser makes the renderer trace Standard for P1 even when P1's file misses load.
    stage(folder / "p1", parts[0][1:], 1, [origins[1]] * 2, 0)
    stage(folder / "p2", parts[1], 2, [origins[2]], 1)
    for i in range(2):
        side = folder / f"p{i + 1}"
        env[f"QUAD_SLOT{i}_CWD"] = str(side)
        with (side / "settings.ini").open("a") as settings:
            settings.write("startup 0\nvolume 0\n")
    pad = folder / "pad.txt"
    pad.write_text(CONNECT + "60 B\n66\n120 B\n126\n180 B\n186\n620 START\n626\n680 A\n686\n760 START\n766\n820 A\n826\n")
    args = ["--slippi-direct", "--engines", str(exe), "--scripts", str(pad), "--iso", iso,
            "--base-port", str(port_base()), "--out", str(folder), "--frames", "3200", "--timeout", "75",
            "--lag-ms", "45", "--stagger", "0.05", "--extra", "--load-settings", "--card-dir", "card",
            "--fighters-dir", "none", "--test-stage", "32", "--backend", "d3d12", "--window", "960x540"]
    ref = origins[1]
    command = [sys.executable, "-B", str(ROOT / "tools/skin_fetch_standin.py"), "--latency-ms", str(latency),
               str(port), f"{ref['mod']}:{ref['file']}:{files[1]}"]
    with (artifacts / f"{latency}-site.log").open("w") as requests, subprocess.Popen(
            command, stdout=requests, stderr=subprocess.STDOUT) as site:
        try:
            wait_for_site(site, port)
            result = run_pair(args, environ=env, ready=lambda logs: direct_games_done(logs, len(expected), replays=True))
        finally:
            site.terminate()
    logs = [(folder / f"p{i}/port.log").read_text(errors="replace") for i in (1, 2)]
    for i, log in enumerate(logs, 1):
        (artifacts / f"{latency}-p{i}.log").write_text(log, encoding="utf-8")
    assert result == 0
    check(*logs, latency, expected)


def check(owner, remote, latency, expected):
    for log in (owner, remote):
        assert log.count("every peer that checks agrees") == len(expected)
        games = log.split("online: match over at frame ")[:-1]
        assert len(games) == len(expected) and not re.search(r"[1-9]\d* mismatched", log)
        assert all("checksums agree through frame" in game for game in games)
    assert "ms for opponent files" not in owner and "waiting for remote[0]" in owner
    (delay, reason), = re.findall(r"setup hash: waited (\d+) ms for opponent files \((\w+)\)", remote)
    reason_expected, low, high = ("finished", 1, 1500) if expected[0] == "pick" else ("limit", 1500, 1600)
    assert reason == reason_expected and low <= int(delay) < high, (reason, delay)
    sent = re.search(r"setup hash \w+ local \(inputs \w+\), sent", remote)
    assert sent and remote.index("ms for opponent files") < sent.start()
    for game, status in zip(remote.split("online: match over at frame ")[:-1], expected, strict=True):
        for choice in ("Standard", "pick"):
            assert draws(game, "PlFx.dat", 2, 1, choice, {0x13E00, 0x13EA0, 0x13F40}) == (status == choice), status
    print(f"{latency} ms/request: held {delay} ms ({reason}), P1 laser on P2: {expected}")


def main():
    disc = require_disc(sys.argv[1])
    fixture = os.environ.get("MU_FX_SLOTS_DIR")
    if not disc or not fixture:
        print("skipped: requires the NTSC 1.02 disc and MU_FX_SLOTS_DIR")
        return SKIP
    with tempfile.TemporaryDirectory(prefix="mu-hold-") as temp:
        root = Path(temp)
        artifacts = Path(os.environ.get("MU_GAME_ARTIFACTS", root))
        artifacts.mkdir(exist_ok=True)
        data = fixtures(root, disc[1], Path(fixture))
        play(*disc, root, artifacts, *data, 300, ["pick"])
        play(*disc, root, artifacts, *data, 2000, ["Standard", "pick"])
    return 0


if __name__ == "__main__":
    sys.exit(main())
