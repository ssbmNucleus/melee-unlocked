"""A waiting Direct peer must survive slow preparation and an in-match Vulkan device reset."""
# SPDX-License-Identifier: GPL-2.0-or-later
import os
from pathlib import Path
import re
import sys
import tempfile

from game_launch import OFFLINE_STUBS, ROOT, SKIP, fresh_env, port_base, require_disc
from online_quad import direct_games_done, main as run_pair


def check(exe, root):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    env = fresh_env("MELEE_TEST_", "SLIPPI_", "QUAD_SLOT", MELEE_GAME_DLL=str(dll),
                    QUAD_SLOT0_ENV="MELEE_TEST_VULKAN_FAULT=4",
                    QUAD_SLOT1_ENV="MELEE_TEST_VK_PREWARM_MS=60000", **OFFLINE_STUBS)
    for i in range(2):
        d = root / f"p{i + 1}"
        d.mkdir()
        env[f"QUAD_SLOT{i}_CWD"] = str(d)
        env[f"QUAD_SLOT{i}_EXTRA"] = "--shader-cache shaders --card-dir card"
    backend = [] if os.environ.get("MU_AGENT_TEST_BACKEND") == "vulkan" else ["--backend", "vulkan"]
    args = ["--slippi-direct", "--engines", str(exe), "--iso", str(iso), "--base-port", str(port_base()),
            "--lag-ms", "40", "--out", str(root), "--timeout", "165", "--extra", *backend,
            "--threaded-renderer", "--window", "640x480", "--scale", "1", "--fighters-dir", "none",
            "--sys-dir", str(ROOT / "port/slippi_sys")]
    assert run_pair(args, environ=env, ready=lambda logs: direct_games_done(logs, 1)) == 0
    reset, delayed = [(root / side / "port.log").read_text(errors="replace") for side in ("p1", "p2")]
    assert reset.count("device lost during") == 1
    after = reset.split("device and swapchain restored")[-1]
    assert after != reset and re.search(r"checksums agree through frame \d+ \(\d+ compared, 0 mismatched\)", after)
    before = delayed.split("online game starts")[0]
    assert before != delayed and "startup seed recipes" in before and "background preparation finished" not in before
    return 0


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="mu-vulkan-pair-", dir=os.environ.get("MU_GAME_ARTIFACTS")) as folder:
        raise SystemExit(check(sys.argv[1], Path(folder)))
