"""Start Slalom with the packaged Training Mode CE data (issue 270)."""
import sys
import tempfile
from pathlib import Path

from game_launch import OFFLINE_STUBS, SKIP, fresh_env, require_disc
from agent_launch import launch_agent


def check(exe, iso, dll, run):
    # Back from Online to 1-P, up to Training Mode, left to Minigames, down to Slalom.
    inputs = [(100, "B"), (170, "DU"), (220, "A"), (300, "DL"), (340, "DD"), (380, "A")]
    script = run / "slalom.txt"
    script.write_text("".join(f"{frame} {button}\n{frame + 6}\n" for frame, button in inputs)
                      + "@scene 0x2B:0\n60 A\n66\n100 START\n106\n", encoding="ascii")
    env = fresh_env(MELEE_GAME_DLL=str(dll.resolve()), MELEE_NO_GC_ADAPTER="1",
                    MELEE_TEST_CSS_CHAR="9", **OFFLINE_STUBS)  # Marth
    args = ["--headless", "--fast", "--fighters-dir", "none", "--card-dir", str(run / "card"),
            "--script", str(script), "--frames", "780"]
    with launch_agent(exe, iso, run, env=env, cwd=run, timeout=60, extra=args) as game:
        code = game.wait()
    log = (run / "port.log").read_text(encoding="utf-8", errors="replace")
    assert code == 0 and not game.timed_out, (code, log[-2000:])
    # The crash was after choosing the drill but before its first gameplay frame.
    _, drill, play = log.partition("[tmce] starting drill slalom")
    assert drill and "scene: major 2B minor 01" in play, log[-2000:]


if __name__ == "__main__":
    disc = require_disc(sys.argv[1])
    if not disc:
        sys.exit(SKIP)
    with tempfile.TemporaryDirectory(prefix="mu_slalom_") as folder:
        check(*disc, Path(folder))
