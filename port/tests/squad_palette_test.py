"""An offline Squad Strike token stays in hand while a fighter has no free color."""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from game_launch import require_disc
from match_digest_test import HERE, SKIP, run_game


def check(exe):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    env = {key: value for key, value in os.environ.items() if not key.startswith("MELEE_TEST_")}
    env.update(
        MELEE_AGENT_COPY="1", MELEE_GAME_DLL=str(dll), MELEE_NO_GC_ADAPTER="1",
        MELEE_TEST_SQUAD_HAND="60:1:c2;60:2:c5;130:1:c9;160:1:c2;198:1:c9;210:1:c2;"
                             "230:1:c9;255:1:c2;285:2:c2;355:2:c1",
    )
    with tempfile.TemporaryDirectory(prefix="mu_squad_palette_") as temp:
        run = Path(temp) / "offline"
        try:
            code = run_game(exe, iso, run, env, ["--headless", "--frames", "880",
                                                "--script", str(HERE / "fixtures" / "squad_palette.txt")])
            log = (run / "port.log").read_text(encoding="utf-8", errors="replace")
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise SystemExit(f"FAIL: {exc}")
        lines = [line.split("] ", 1)[-1] for line in log.splitlines() if "[game] squad:" in line]
        picks = [line for line in lines if line.startswith("squad: P2 token")]
        expected = ["squad: P2 token 2 put down on 2:3", "squad: P2 token 3 put down on 1:0"]
        if (code or "squad: P1 lineup 2:0,2:1,2:2,2:3" not in lines
                or "squad: P2 pick refused, no free color" not in lines or picks != expected):
            raise SystemExit(f"FAIL: game exited {code}\n" + "\n".join(lines))
    print("ok   a full Fox palette refused P2's token; it stayed in hand, then took the freed color")
    return 0


if __name__ == "__main__":
    sys.exit(check(sys.argv[1]))
