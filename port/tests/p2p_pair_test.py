"""Two instances play one peer-to-peer rollback match on loopback and agree on every checksum.

    python port/tests/p2p_pair_test.py <path to melee_source.exe> [--delayed] [--different-delays]

A wrapper around tools/p2p_pair.py (Fox against Marth on Final Destination, its default bot script):
PASS there needs the handshake, the match started, checksums compared with 0 mismatched, no desync or
crash, both fighters drawn in both windows (the game's model draw count per port), and the same
descriptor and input transcript on both sides. This also reads its table and fails on any mismatched
count above 0, and names a fighter that was not drawn. UDP ports: MU_TEST_BASE_PORT and the next one
(tools/run_tests.py sets it from this worktree's own range; without it, that range from
tools/new_worktree.py's registry, else 41300). With --delayed,
the proxy uses 60 ms one-way delay and 5 ms jitter, and each side must load a saved frame
and finish the match normally.
With --different-delays, P1 uses 2 frames and P2 uses 3 through their local Input delay settings.
Only P1 draws hitboxes. Compare the finalized state trace as well as the peer checksums.

Needs the player's own disc (MELEE_TEST_ISO; tools/run_tests.py finds it) and the game library beside
the program (or MELEE_GAME_DLL). Without either it says so and exits 77 (skipped).
"""
import argparse
import hashlib
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from game_launch import COVERAGE_TIMEOUT_FACTOR, fresh_env, port_base, require_disc, shared_sysgen_dir
from plugin_fighter_fixture import FIGHTERS, ROOT, SKIP, approve_plugins, require_fighter, stage_fixtures, verified_log
from replay_compare import parse_slp
from digest_compare import read_trace_log

DELAYED_FRAMES = 3600  # original full bot script with wall-clock lag and jitter
NATIVE_FRAMES = 3000   # same complete bot match, with about 800 retraces left for startup and cleanup
LIMIT = (DELAYED_FRAMES / 40 + 120) * COVERAGE_TIMEOUT_FACTOR


def check_delayed_logs(out):
    problems = []
    for slot in ("P1", "P2"):
        folder = Path(out) / slot.lower()
        logs = "\n".join(path.read_text(encoding="utf-8", errors="replace")
                         for path in (folder / "port.log", folder / "log.txt") if path.is_file())
        loads = max((int(n) for n in re.findall(r"online: (\d+) loads, \d+ captures, \d+ skips", logs)),
                    default=0)
        # The game reports end methods 1 (time) and 2 (stocks). Winner -1 is a tie.
        outcomes = re.findall(r"online: game report sent: game \d+, winner (-?\d+), end method (\d+)", logs)
        finished = bool(outcomes) and all(int(winner) >= -1 and method in ("1", "2")
                                          for winner, method in outcomes)
        print(f"{slot}: {loads} rollback loads, normal finish {'yes' if finished else 'no'}")
        if not loads:
            problems.append(f"{slot} logged no successful rollback loads")
        if not finished:
            problems.append(f"{slot} did not finish the match normally")
        for error in ("DESYNC DETECTED", "rollback load failed"):
            if error in logs:
                problems.append(f"{slot} logged {error}")
    return problems


def check(exe, delayed=False, plugins=False, different_delays=False):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    port = port_base()
    env = fresh_env(MELEE_GAME_DLL=str(dll.resolve()))
    with tempfile.TemporaryDirectory(prefix="mu_p2p_pair_") as out:
        fighters = "none"
        if plugins:
            fighters = Path(out) / "fighters"
            if not stage_fixtures(dll, fighters):
                return SKIP
            digest = hashlib.sha256(dll.read_bytes()).hexdigest()
            env["MELEE_TEST_MODS_SCOPE"] = "release"
            for side in ("p1", "p2"):
                approve_plugins(exe, iso, Path(out) / side, fighters, env)
                (Path(out) / side / "settings.ini").write_text("modsfighters 1\n", encoding="ascii")

        # The pair tool puts each slot's user data in this scratch folder. Use the source tree's
        # Sys folder because a Windows build folder has no Sys files or deltas of its own.
        frames = DELAYED_FRAMES if delayed else NATIVE_FRAMES
        cmd = [sys.executable, "-B", str(ROOT / "tools" / "p2p_pair.py"), "--finish-on-result", "--exe", str(exe), "--iso", iso,
               "--base-port", str(port), "--frames", str(frames), "--stagger", "0.05", "--out", out]
        if delayed:
            cmd += ["--lag-ms", "60", "--jitter-ms", "5"]
        if different_delays:
            env["MELEE_TRACE_P2P_PADS"] = "1"
            p1 = Path(out) / "p1"
            p1.mkdir(exist_ok=True)
            with (p1 / "settings.ini").open("a", encoding="ascii") as settings:
                settings.write("show_hitboxes 1\ncommunity_codes E0000\n")
            cmd += ["--use-input-delay-setting", "--extra-p1=--input-delay 2", "--extra-p2=--input-delay 3"]
        if plugins:
            cmd += ["--chars", "26:27"]
        cmd += ["--extra", "--sys-dir", str(ROOT / "port" / "slippi_sys"), "--fighters-dir", str(fighters)]
        if plugins or different_delays:
            cmd.append("--load-settings")
        sysgen = shared_sysgen_dir()
        if sysgen is not None:
            cmd += ["--sysgen-data-dir", str(sysgen)]
        began = time.monotonic()
        try:
            run = subprocess.run(cmd, cwd=str(ROOT), env=env, capture_output=True, text=True, errors="replace",
                                 timeout=LIMIT)
        except subprocess.TimeoutExpired as exc:
            raise SystemExit(f"FAIL: p2p_pair.py still running after {LIMIT:.0f} s\n{exc.stdout or ''}")
        report = run.stdout + run.stderr
        print(report)
        rows = re.findall(r"^P([12])\s+(-?\d+)\s+\w+\s+\w+\s+(\d+)\s+(\d+)", report, re.M)
        problems = []
        if len(rows) != 2:
            problems.append("no result table for both instances")
        for slot, exit_code, compared, mismatched in rows:
            if int(mismatched):
                problems.append(f"P{slot} {mismatched} checksums mismatched")
            if not int(compared):
                problems.append(f"P{slot} compared no checksums")
            if (delayed or plugins or different_delays) and int(exit_code):
                problems.append(f"P{slot} exited with code {exit_code}")
        for line in re.findall(r"^\s+(P[12] game \d+: .*(?:NOT DRAWN|no fighter model draw counts).*)$", report, re.M):
            problems.append(line)
        if run.returncode != 0 or "\nPASS" not in report:
            problems.append(f"p2p_pair.py exit {run.returncode}, no PASS")
        if delayed:
            problems.extend(check_delayed_logs(out))
        if different_delays:
            states = []
            for slot, delay in ((1, 2), (2, 3)):
                log = Path(out) / f"p{slot}" / "port.log"
                text = log.read_text(encoding="utf-8", errors="replace")
                if f"p2p: mu_net: match starts: input delay {delay}," not in text:
                    problems.append(f"P{slot} did not start with {delay} frames of input delay")
                if ("[codes] drew online attack hitbox" in text) != (slot == 1):
                    problems.append(f"P{slot} unexpected hitbox display")
                states.append(read_trace_log(log, text))
            common = states[0].keys() & states[1].keys()
            differences = [f for f in common if states[0][f] != states[1][f]]
            if not common or differences:
                problems.append(f"hitboxes: no shared states or different state at {min(differences, default=None)}")
            print(f"Hitboxes P1 on, P2 off: {len(common)} shared states, {len(differences)} differences")
        if problems:
            raise SystemExit("FAIL: " + "; ".join(problems))
        if plugins:
            for side in ("p1", "p2"):
                folder = Path(out) / side
                log = verified_log(folder, dll.resolve(), digest)
                for name in FIGHTERS:
                    require_fighter(log, name)
                replay, = (folder / "replays").rglob("*.slp")
                _, states, _ = parse_slp(replay)
                first = states[min(states)]
                assert (first[(0, 0)]["char"], first[(1, 0)]["char"]) == (27, 28), (
                    f"{side}: recorded fighters were not Shulk and Wolf")
        print(f"ok   0 mismatched over {', '.join(r[2] for r in rows)} checksums ({time.monotonic() - began:.0f} s)")
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe")
    parser.add_argument("--delayed", action="store_true")
    parser.add_argument("--plugins", action="store_true", help="play the installed Shulk and Wolf fixtures")
    parser.add_argument("--different-delays", action="store_true", help="play with different local Input delay settings")
    args = parser.parse_args()
    sys.exit(check(args.exe, args.delayed, args.plugins, args.different_delays))
