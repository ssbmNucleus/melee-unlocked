"""Pace and fallback for offline Gallery scripts."""
# SPDX-License-Identifier: GPL-2.0-or-later
import os
import re
import subprocess
import sys


def time_scale():
    if os.environ.get("MU_GAME_SLOW") == "1":
        return 1.0
    pace = os.environ.get("MU_GAME_PACE", "real")
    if pace in ("real", "unpaced"):
        return 1.0
    kind, _, value = pace.partition(":")
    if kind == "scaled":
        scale = float(value)
        if 1.0 < scale <= 16.0:
            return scale
    raise SystemExit(f"Invalid game pace: {pace!r}")


def scaled_env(env, scale):
    if scale > 1.0:
        return dict(env, MELEE_TEST_TIME_SCALE=f"{scale:g}")
    return env


def check_pace(log, scale, frames, name):
    if scale == 1.0:
        return
    match = re.search(r"^pacer: (\d+) of (\d+) paced frames ended after their deadline \(time scale ([\d.]+)\)$",
                      log, re.MULTILINE)
    if match:
        late, paced = map(int, match.groups()[:2])
        print(f"pace: {name}: scale {match[3]}, {late} of {paced} frames late (expected {frames})", flush=True)
        if float(match[3]) == scale and paced == frames and 0 <= late <= 0.05 * paced:
            return
    print(f"pace: {name}: scaled schedule unverified, rerunning test at 60 Hz", flush=True)
    raise SystemExit(subprocess.call([sys.executable, "-B", *sys.argv], env=dict(os.environ, MU_GAME_SLOW="1")))
