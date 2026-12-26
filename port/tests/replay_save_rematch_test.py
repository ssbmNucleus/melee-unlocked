"""Play two Direct games while the first replay save is held on the write worker."""
# SPDX-License-Identifier: GPL-2.0-or-later
import csv
import os
from pathlib import Path
import re
import sys
import tempfile

from game_launch import disc_path
from slippi_chat_pair_test import CONNECT, ROOT

sys.path.insert(0, str(ROOT / "tools"))
from online_quad import direct_games_done, main as run_pair
from replay_compare import parse_slp
from run_tests import shared_sysgen_dir, worktree_ports


def check_replay(path):
    start, post, pre = parse_slp(path)
    data = path.read_bytes()
    length = int.from_bytes(data[11:15], "big")
    assert length and data[15 + length:].startswith(b"U\x08metadata{"), path
    raw = data[15:15 + length]
    sizes = {raw[i]: int.from_bytes(raw[i + 1:i + 3], "big") for i in range(2, 1 + raw[1], 3)}
    pos = 1 + raw[1]
    while pos < length:
        last = raw[pos]
        pos += 1 + sizes[last]
    assert last == 0x39 and min(post) == min(pre) == -123 and max(post) >= 295, path
    return int.from_bytes(start[0x2F1:0x2F5], "big")


def check(exe, iso, out, port):
    env = {key: value for key, value in os.environ.items() if not key.startswith(("MELEE_TEST_", "QUAD_SLOT"))}
    default_dll = exe.with_name("melee_game.dll" if os.name == "nt" else "melee_game.so")
    dll = Path(os.environ.get("MELEE_GAME_DLL", str(default_dll))).resolve()
    env.update(MELEE_AGENT_COPY="1", MELEE_NO_GC_ADAPTER="1", MELEE_ONLINE_TEST_TIMER="5",
               MELEE_TEST_REPLAY_WRITE_DELAY_MS="18000", MELEE_GAME_DLL=str(dll))
    sysgen = shared_sysgen_dir()
    if sysgen is not None:
        env["MELEE_TEST_SYSGEN_CACHE"] = str(sysgen)
    scripts = []
    for slot, char in enumerate((0, 8)):
        player = out / f"p{slot + 1}"
        player.mkdir(parents=True)
        (player / "settings.ini").write_text("startup 0\nvolume 0\ndiscordon 0\n", encoding="ascii")
        env[f"QUAD_SLOT{slot}_CWD"] = str(player)
        env[f"QUAD_SLOT{slot}_ENV"] = f"MELEE_TEST_CSS_CHAR={char}"
        env[f"QUAD_SLOT{slot}_EXTRA"] = "--load-settings --card-dir card"
        script = player / "script.txt"
        # Match-relative inputs mark each game and ready up again after the first one.
        script.write_text(CONNECT + "160 DL\n166\n620 START\n626\n680 A\n686\n"
                          "760 START\n766\n820 A\n826\n", encoding="ascii")
        scripts.append(str(script))
    args = ["--slippi-direct", "--engines", str(exe),
           "--scripts", ",".join(scripts), "--iso", str(iso), "--frames", "2775", "--base-port", str(port),
           "--out", str(out), "--timeout", "100", "--stagger", "0.15", "--extra",
           "--fighters-dir", "none", "--sys-dir", str(ROOT / "port/slippi_sys"), "--test-stage", "32"]
    assert run_pair(args, environ=env, ready=lambda logs: direct_games_done(logs, 2, replays=True)) == 0
    for slot in (1, 2):
        player = out / f"p{slot}"
        log = (player / "port.log").read_text(errors="replace")
        starts = list(re.finditer("slippi: online game starts", log))
        saves = list(re.finditer("replay: recording written to", log))
        assert len(starts) == len(saves) == 2, f"P{slot}: expected two starts and saves, got {len(starts)}/{len(saves)}"
        assert starts[1].start() < saves[0].start(), f"P{slot}: match two waited for match one's save"
        assert "checksums agree through frame" in log[starts[1].start():saves[0].start()], (
            f"P{slot}: match two did not exchange inputs while the first save was held")
        paths = list(player.rglob("*.slp"))
        assert sorted(check_replay(path) for path in paths) == [1, 2], paths
        assert not list(player.rglob("*.part")), player
        for path in paths:
            with path.with_suffix(".trace").open(newline="") as stream:
                marks = {row["mark"] for row in csv.DictReader(stream)} - {"0"}
            assert marks == {"2"}, (path, marks)
        print(f"P{slot}: second game started while the first save was held. Both replays and traces are complete.")


if __name__ == "__main__":
    exe = Path(sys.argv[1]).resolve()
    iso = disc_path()
    if iso is None:
        sys.exit(77)
    port = int(os.environ.get("MU_TEST_BASE_PORT") or worktree_ports() or 41300) + 40
    if len(sys.argv) > 2:
        check(exe, iso.resolve(), Path(sys.argv[2]).resolve(), port)
    else:
        with tempfile.TemporaryDirectory(prefix="mu_replay_save_", dir=Path.cwd()) as temp:
            check(exe, iso.resolve(), Path(temp), port)
