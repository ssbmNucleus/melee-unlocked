"""The Windows game must reach and keep running L-Cancel Training without any mods."""
import csv
from pathlib import Path
import sys
import tempfile

from game_launch import OFFLINE_STUBS, SKIP, fresh_env, require_disc
from match_digest_test import run_game


def check(exe):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    env = fresh_env(MELEE_GAME_DLL=str(dll.resolve()), MELEE_NO_GC_ADAPTER="1",
                    MELEE_TEST_CSS_CHAR="11", **OFFLINE_STUBS)
    with tempfile.TemporaryDirectory(prefix="tmce_lcancel_") as folder:
        root = Path(folder)
        script = root / "pads.txt"
        # Online -> 1-P -> Training Mode -> General Tech -> L-Cancel -> Ness -> Battlefield.
        script.write_text("85 B\n90\n150 DU\n155\n190 A\n195\n230 DR\n235\n260 DD\n265\n370 A\n375\n"
                          "515 A\n520\n575 START\n580\n710 sy=100\n713\n765 A\n770\n", encoding="ascii")
        run = root / "play"
        code = run_game(exe, iso, run, env, ["--script", str(script), "--frames", "1100"])
        log = (run / "port.log").read_text(errors="replace")
        assert "training mode: no " not in log, f"Training Mode CE is off: no TM/*.dat beside {dll}"
        assert code == 0 and "starting drill lcancel" in log, (code, log[-1500:])
        with (run / "digest.csv").open() as digest:
            frames = sum(row["scene_major"] == "0000002B" and row["scene"] == "00000001"
                         and row["p0_present"] == "00000001" for row in csv.DictReader(digest))
        assert frames >= 200, (frames, log[-1500:])
        print(f"L-Cancel Training ran for {frames} frames with a fighter present.")
    return 0


if __name__ == "__main__":
    sys.exit(check(sys.argv[1]))
