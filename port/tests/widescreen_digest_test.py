"""Changing the display aspect preserves a seeded match with offscreen damage."""

import struct
import sys
import tempfile
from pathlib import Path

from game_launch import OFFLINE_STUBS, SKIP, fresh_env, require_disc
from match_digest_test import FRAMES, compare, read_digest_csv, rows_digest, run_game

MODES = {
    "Native": "aspect_ratio 0\n",
    "16:9": "aspect_ratio 2\n",
    "16:10": "aspect_ratio 3\n",
    "21:9": "aspect_ratio 5\ntruewscustomw 21\ntruewscustomh 9\n",
}

# Jigglypuff leaves Final Destination, drifts right and uses its air jumps to
# stay outside the retail camera. Ness is idle and neither player attacks.
INPUT = """0
0 p=2
130 p=2 sx=127
161 p=2 sx=127 Y
162 p=2 sx=127
197 p=2 sx=127 Y
198 p=2 sx=127
230 p=2 sx=127 Y
231 p=2 sx=127
257 p=2
263 p=2 Y
264 p=2
296 p=2 Y
297 p=2
329 p=2 Y
330 p=2
362 p=2 Y
363 p=2
395 p=2 sx=127
480 p=2
"""


def damage_frames(frames):
    previous = 0.0
    events = []
    for frame, row in frames.items():
        percent = struct.unpack(">f", bytes.fromhex(row["p1_percent"]))[0]
        if percent > previous:
            events.append((frame, percent - previous))
        previous = percent
    return events


def check(exe):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    env = fresh_env(MELEE_GAME_DLL=str(dll.resolve()), MELEE_NO_GC_ADAPTER="1", **OFFLINE_STUBS)
    with tempfile.TemporaryDirectory(prefix="mu_widescreen_digest_") as scratch:
        root = Path(scratch)
        script = root / "inputs.txt"
        script.write_text(INPUT, encoding="ascii")
        runs = []
        extra = ["--load-settings", "--boot-match", "--match", "32:11/x2:15/x2", "--script", str(script),
                 "--rng-seed", "0x12345678", "--frames", "1200"]
        for mode, setting in MODES.items():
            run = root / mode.replace(":", "x")
            assert run_game(exe, iso, run, env, extra, settings="discordon 0\n" + setting) == 0, mode
            digest = run / "digest.csv"
            rows = read_digest_csv(digest, digest.read_text(encoding="ascii"))
            prefix = {frame: rows[frame] for frame in range(FRAMES)}
            damage = damage_frames(prefix)
            assert damage == [(173, 1.0), (233, 1.0), (293, 1.0)], (mode, damage)
            print(f"{mode}: {rows_digest(prefix)}, offscreen damage at {[frame for frame, _ in damage]}")
            runs.append((mode, prefix))
        same, detail = compare(runs)
        print(detail)
        assert same
    return 0


if __name__ == "__main__":
    sys.exit(check(sys.argv[1]))
