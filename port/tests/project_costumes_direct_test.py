"""A project replacement is visible locally, and Direct and replays keep its retail slot."""
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
import tempfile

from game_launch import fresh_env, port_base, require_disc

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from agent_launch import launch_agent
from companion_texture_diagnostic import read_disc_file
from online_quad import main as run_pair
from replay_compare import parse_slp

INPUT = """360 A
368
@scene 8:0
0
80 A
88
{color}300 START
308
410 Z
418
460 START
468
510 A
518
@matchrt
0
160 A
166
"""


def check(exe, iso, dll, out):
    port = port_base(40)
    env = fresh_env("MELEE_TEST_", "QUAD_SLOT", MELEE_GAME_DLL=str(dll), MELEE_ONLINE_TEST_TIMER="5",
                    MELEE_TEST_MOD_BROWSER_API=f"http://127.0.0.1:{port + 2}/api/public/v1")
    common = ["--no-remember-iso", "--fighters-dir", "none"]
    scripts = []
    for i, fighter in enumerate((2, 10)):
        run = out / f"p{i + 1}"
        run.mkdir(parents=True)
        (run / "settings.ini").write_text("startup 0\ndiscordon 0\nopponentskins 1\n", encoding="ascii")
        script = run / "input.txt"
        script.write_text(INPUT.format(color="140 X\n146\n" if i == 0 else ""), encoding="ascii")
        env[f"QUAD_SLOT{i}_ENV"] = f"MELEE_TEST_CSS_CHAR={fighter}"
        scripts.append(str(script))

    # The retail green model has distinct visuals and can be served over orange's retail skeleton.
    model = read_disc_file(iso, "PlFxGr.dat")
    asset = f"costume-{hashlib.sha256(model).hexdigest()}"
    costume = out / "PlFxGr.dat"
    costume.write_bytes(model)
    with launch_agent(exe, iso, out / "p1", timeout=30, env=env,
                      extra=[*common, "--import-cosmetic", str(costume)]) as install:
        assert install.wait() == 0, install.log_path.read_text(errors="replace")
    profile = out / "p1/CosmeticMods"
    (profile / "project-costumes.json").write_text(json.dumps({
        "version": 1, "removed": {"PlFxNr.dat": 4}, "replacements": {"PlFxOr.dat:1": asset},
    }), encoding="ascii")
    (profile / "nucleus-origins.json").write_text(json.dumps({
        asset: {"mod": 90001, "file": 90002, "sha256": asset.removeprefix("costume-")},
    }), encoding="ascii")

    status = run_pair(["--players", "2", "--slippi-direct", "--engines", str(exe), "--iso", str(iso),
                       "--scripts", ",".join(scripts), "--base-port", str(port), "--out", str(out),
                       "--frames", "2000", "--timeout", "105", "--stagger", "0.15",
                       "--extra", *common, "--load-settings", "--test-stage", "32"], environ=env)
    assert status == 0, "Direct pair must start, compare checksums and finish without mismatches"
    local, remote = ((out / f"p{i}/port.log").read_text(errors="replace") for i in (1, 2))
    dressed = "port 0 wears its own PlFxOr.dat"
    assert dressed in local and asset in local, "the sender never drew the replacement in the match"
    assert re.search(r"received selections from player 0 \(char 2 color 1 stage ", remote), remote[-8000:]
    assert dressed not in remote and "wants mod 90001 file 90002" not in remote, "the replacement reached the peer"

    for i in (1, 2):
        replay, = (out / f"p{i}").glob("*.slp")
        start, _, _ = parse_slp(replay)
        assert (start[0x65], start[0x68]) == (2, 1), "Game Start must contain the retail fighter and slot"
    replay, = (out / "p1").glob("*.slp")
    with launch_agent(exe, iso, out / "clean-replay", timeout=70, env=env, extra=[
        *common, "--fast", "--time-base", "1", "--frames", "1800", "--replay", str(replay),
    ]) as playback:
        assert playback.wait() == 0, playback.log_path.read_text(errors="replace")
    log = (out / "clean-replay/port.log").read_text(errors="replace")
    assert "replay: match scene ends at frame" in log and dressed not in log, "the clean replay must play the retail slot"
    print("PASS: Direct received Fox's retail slot 1, and both replays retained it")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    found = require_disc(args.exe)
    if not found:
        return 77
    exe, iso, dll = found
    if args.out:
        check(exe, Path(iso), dll, args.out.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="mu_project_costumes_") as temp:
            check(exe, Path(iso), dll, Path(temp))
    return 0


if __name__ == "__main__":
    sys.exit(main())
