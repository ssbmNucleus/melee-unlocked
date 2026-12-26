"""Compare the first 120 match presents with and without a populated Vulkan cache."""
# SPDX-License-Identifier: GPL-2.0-or-later
import os
from pathlib import Path
import re
import sys
import tempfile

from game_launch import OFFLINE_STUBS, SKIP, fresh_env, require_disc
from match_digest_test import HERE, run_game

FIRST_MATCH = 1401
FIRST_CAPTURE = FIRST_MATCH + 124  # Ready is over by the start of the capture interval.
FRAMES = 120
END = FIRST_CAPTURE + FRAMES + 300  # keep playing past the device-loss injection too


def check(exe, root):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    env = fresh_env("MELEE_TEST_", "SLIPPI_", MELEE_GAME_DLL=str(dll),
                    MELEE_NO_GC_ADAPTER="1", SDL_VIDEO_HIGHDPI_DISABLED="1",
                    MELEE_TEST_VK_PIPELINE_TRACE="1", **OFFLINE_STUBS)
    # A private cache starts empty and is populated by the first run. Use a different
    # user directory for the second run so a saved memory card cannot change the script.
    cache = root / "shaders"
    backend = [] if os.environ.get("MU_AGENT_TEST_BACKEND") == "vulkan" else ["--backend", "vulkan"]
    match = [*backend, "--load-settings", "--window", "640x480", "--scale", "1", "--aspect", "4:3",
             "--shader-cache", str(cache), "--time-base", "1", "--rng-seed", "0x12345678",
             "--match", "31:11:13/c7", "--script", str(HERE / "fixtures/digest_vs.txt"), "--frames", str(END)]
    settings = "discordon 0\nvsync 0\nvsyncchoice 1\n"
    runs = [root / temperature for temperature in ("cold", "warm")]
    for run in runs:
        present = run / "present.csv"
        run_env = dict(env, MELEE_TEST_VK_PRESENT_TRACE=str(present))
        code = run_game(exe, iso, run, run_env,
                        [*match, "--capture", str(run / "frame.ppm"), "--capture-frame", str(FIRST_CAPTURE),
                         "--capture-burst", str(FRAMES)], settings=settings)
        log = (run / "port.log").read_text(encoding="utf-8", errors="replace")
        assert code == 0 and re.search(r"^vulkan: .+, internal resolution EFB x", log, re.M), log[-4000:]
        assert f"scene: major 02 minor 02 (frame {FIRST_MATCH})" in log, log[-4000:]
        source = "startup seed" if run.name == "cold" else "cached"
        assert re.search(rf"vulkan: prewarmed [1-9]\d* pipelines from \d+ {source} recipes", log), (
            f"{run.name} cache did not prepare any pipelines from {source}")
        if run == runs[0]:
            prepared = re.search(r"prewarmed (\d+) pipelines from (\d+) startup seed", log)
            assert prepared and prepared[1] == prepared[2], "incomplete startup seed"
        live_frames = [int(match) for match in re.findall(r"^\d+,2,2,([1-9]\d*),\d+$", present.read_text(), re.M)]
        assert len(live_frames) >= FRAMES and max(live_frames) >= FRAMES, f"{run.name}: live interval was not drawn"
        live = re.findall(r"vkpipe,game,\d+,2,2,[1-9]\d*,[^\n]+", log)
        assert not live, f"{run.name}: {len(live)} pipeline creations during live play: {live[:3]}"
        captures = sorted(run.glob("frame_*.ppm"))
        assert len(captures) == FRAMES, f"{run}: captured {len(captures)}/{FRAMES} frames\n{log[-2500:]}"
    cold, warm = runs
    assert (cold / "digest.csv").read_bytes() == (warm / "digest.csv").read_bytes(), "match simulation changed"
    different = []
    for frame in range(FIRST_CAPTURE, FIRST_CAPTURE + FRAMES):
        name = f"frame_{frame:05d}.ppm"
        if (cold / name).read_bytes() != (warm / name).read_bytes():
            different.append(frame)
    assert not different, f"{len(different)}/{FRAMES} cold Vulkan presents differ: {different}"
    print(f"All {FRAMES} cold Vulkan presents match the warmed reference.")

    # A second device that refuses to start must leave the simulation running
    # in this same process. Time base and input script match the healthy runs.
    fallback = root / "fallback"
    code = run_game(exe, iso, fallback, dict(env, MELEE_TEST_VULKAN_FAULT="5"), match, settings=settings)
    log = (fallback / "port.log").read_text(encoding="utf-8", errors="replace")
    assert code == 0 and re.search(r"continuing play on (D3D1[12]|OpenGL)", log), log[-3000:]
    assert (fallback / "digest.csv").read_bytes() == (cold / "digest.csv").read_bytes(), "fallback changed simulation"
    return 0


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="mu-vulkan-", dir=os.environ.get("MU_GAME_ARTIFACTS")) as folder:
        raise SystemExit(check(sys.argv[1], Path(folder)))
