"""Record Wolf vs. Pikachu, compare the replay's states, and refuse it without Wolf's plugin."""

import hashlib
import os
from pathlib import Path
import sys
import tempfile

from game_launch import require_disc
from plugin_fighter_fixture import (ROOT, SKIP, approve_plugins, launch_agent, read_log,
                                    require_fighter, stage_fixtures, verified_log)
from replay_compare import compare_posts, parse_slp
from run_tests import shared_sysgen_dir


def play(exe, iso, folder, fighters, env, args, expected, dll, digest):
    sysgen = shared_sysgen_dir(folder / "sysgen")
    with launch_agent(exe, iso, folder, timeout=65, env=env,
                      extra=["--headless", "--fast", "--time-base", "0", "--sysgen-data-dir", str(sysgen),
                             "--fighters-dir", str(fighters), "--replay-dir", str(folder / "replays"), *args]) as run:
        status = run.wait()
        assert not run.timed_out and status == expected, (status, read_log(folder, "log.txt")[-6000:])
    return verified_log(folder, dll, digest)


def check(exe):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    dll_sha = hashlib.sha256(dll.read_bytes()).hexdigest()
    env = dict(os.environ, MELEE_GAME_DLL=str(dll), MELEE_NO_GC_ADAPTER="1", MELEE_REPLAY_SAVE_WATCHED="1",
               MELEE_TEST_MODS_SCOPE="fighters")
    with tempfile.TemporaryDirectory(prefix="mu_plugin_replay_") as temp:
        root = Path(temp)
        fighters = root / "fighters"
        if not stage_fixtures(dll, fighters):
            return SKIP
        record, playback, refused, unapproved = (root / n for n in ("record", "playback", "refused", "unapproved"))
        for folder in (record, playback):
            approve_plugins(exe, iso, folder, fighters, env, ("wolf",))
        match_script = root / "match.txt"
        match_body = (ROOT / "port/tests/fixtures/digest_vs.txt").read_text(encoding="ascii").split("@match\n", 1)[1]
        match_script.write_text(match_body, encoding="ascii")
        replay_log = play(exe, iso, record, fighters, env,
                          ["--boot-match", "--record-native", "--match", "31:35:13", "--rng-seed", "0x12345678",
                           "--script", str(match_script), "--frames", "650"],
                          0, dll, dll_sha)
        require_fighter(replay_log, "wolf")
        replay, = (record / "replays").rglob("*.slp")
        start, expected, _ = parse_slp(replay)
        assert start[0x65] == 27 and expected[min(expected)][(0, 0)]["char"] == 28, "Wolf was replaced by a retail fighter"
        assert expected[min(expected)][(1, 0)]["char"] == 12, "port 2 did not record Pikachu"
        plugin_hash = hashlib.sha256((fighters / "wolf.mufighter").read_bytes()).hexdigest()
        data = replay.read_bytes()
        footer = data[15 + int.from_bytes(data[11:15], "big"):]
        assert b"nucleusPlugins" in footer and b"wolf.mufighter" in footer and plugin_hash.encode() in footer

        args = ["--replay", str(replay), "--frames", "1400"]
        log = play(exe, iso, playback, fighters, env, args, 0, dll, dll_sha)
        require_fighter(log, "wolf")
        assert "replay: match starts" in log
        watched, = (playback / "replays").rglob("*.slp")
        _, actual, _ = parse_slp(watched)
        comparison = compare_posts(expected, actual)
        assert comparison["gate_pass"], comparison
        print(f"{comparison['frames']} replay frames, {comparison['player_frames']} player states, zero mismatches")

        # Keep Wolf's data in place while checking both absence and lack of approval.
        log = play(exe, iso, unapproved, fighters, env, args, 5, dll, dll_sha)
        assert "blocked, not approved" in log, log[-4000:]
        (fighters / "wolf.mufighter").unlink()
        for folder, log in ((unapproved, log), (refused, play(exe, iso, refused, fighters, env, args, 5, dll, dll_sha))):
            expected_error = f"Missing fighter for this replay: Wolf (wolf.mufighter, SHA-256 {plugin_hash})"
            assert expected_error in log and "replay: match starts" not in log, log[-4000:]
            assert not list((folder / "replays").rglob("*.slp"))
            print(f"{folder.name}: {expected_error}")
    return 0


if __name__ == "__main__":
    sys.exit(check(sys.argv[1]))
