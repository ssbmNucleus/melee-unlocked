"""Gate Particles on an asymmetric, delayed Direct match against retail."""
# SPDX-License-Identifier: GPL-2.0-or-later

import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import zipfile

from game_launch import OFFLINE_STUBS, ROOT, SKIP, fresh_env, port_base, require_disc
from agent_launch import COVERAGE_TIMEOUT_FACTOR
from companion_texture_diagnostic import read_disc_file
from css_shield_picker_test import png
from effect_owner_test import draws, fox_parts, stage_profile
from online_quad import direct_games_done, main as run_pair, parse_log
from skin_rematch_test import wait_for_site


def sha(data):
    return hashlib.sha256(data).hexdigest()


def fixtures(root, iso, fixture):
    shine, _, laser, gun = fox_parts(iso, fixture)
    green = bytearray(laser[-1])
    for start in (0x13E00, 0x13EA0, 0x13F40):
        for vertex in range(23):
            at = 32 + start + 4 + 4 * vertex
            green[at:at + 2] = b"\x83\xe0"
    parts = ((shine, laser, gun), ((*laser[:-1], green),))

    clean = read_disc_file(Path(iso), "PlFx.dat")
    combined = bytes(a if a != c else b for a, b, c in zip(laser[-1], gun[-1], clean))
    archive = root / "fox.zip"
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as packed:
        packed.writestr("PlFx.dat", combined)
    paths = (root / "shine.dat", archive, root / "green.dat")
    paths[0].write_bytes(shine[-1])
    paths[2].write_bytes(green)
    origins = [dict(mod=10400 + i, file=10410 + i, sha256=sha(path.read_bytes())) for i, path in enumerate(paths)]
    return parts, paths, origins


def stage(folder, parts, port, origins, show):
    stage_profile(folder, parts, port)
    state_path = folder / "CosmeticMods/state.json"
    state = json.loads(state_path.read_text())
    for asset, origin in zip(state["catalog"]["assets"], origins, strict=True):
        asset["source"]["effect_origin"] = origin
    state_path.write_text(json.dumps(state))
    enabled = int(bool(parts))
    (folder / "settings.ini").write_text(f"modsparticles {enabled}\nopponentskins {show}\ndiscordon 0\n")


def inputs(root):
    pad = root / "fox.txt"
    moves = [(150, "sy=-127 B"), (192, "B"), (222, "B"), (252, "B"),
             (282, "sy=-127 B"), (324, "B"), (354, "B"), (384, "B"),
             (415, "sy=-127 B"), (455, "B")]
    pad.write_text("@match\n" + "".join(f"{frame} {buttons}\n{frame + 3}\n" for frame, buttons in moves))
    return pad


def laser_before_crossing(capture):
    _, size, _, pixels = capture.read_bytes().split(b"\n", 3)
    width, height = map(int, size.split())
    assert width * 9 == height * 16
    # Require a visible length of each projectile on its shooter's side.
    for side in (0, 1):
        for y in range(height // 3, height * 2 // 3):
            start = 3 * (y * width + width * side // 2)
            row = pixels[start:start + 3 * (width // 2)]
            count = sum(g > 190 and (b > 190 if side == 0 else b < 140) and r < 160
                        for r, g, b in zip(row[::3], row[1::3], row[2::3]))
            if count >= width // 28:
                break
        else:
            return False
    return True


def play(exe, iso, root, artifacts, name, pad, staged, origins, env, *, show=(1, 1), pressure=False):
    folder = root / name
    capture = name == "both-on"
    env = env.copy()
    if pressure:
        env["MELEE_TEST_FX_PRESSURE"] = "1"
    for seat in (1, 2):
        side = folder / f"p{seat}"
        stage(side, staged[seat - 1], seat, origins[seat - 1], show[seat - 1])
        options = f"--online-test direct:2:{seat - 1}"
        if capture:
            options += " --capture match.ppm --capture-burst 88"
            env["MELEE_TEST_CAPTURE_MATCH_FRAME"] = "160"
        env[f"QUAD_SLOT{seat - 1}_CWD"] = str(side)
        env[f"QUAD_SLOT{seat - 1}_EXTRA"] = options
    args = ["--slippi-direct", "--engines", str(exe), "--scripts", str(pad), "--iso", iso,
            "--base-port", str(port_base()), "--out", str(folder), "--frames", "1500", "--timeout", "20",
            "--lag-ms", "45", "--stagger", "0.05", "--extra", "--load-settings",
            "--fighters-dir", "none", "--input-delay", "0", "--rng-seed", "0x12345678",
            "--test-stage", "32", "--backend", "d3d12", "--window", "1280x720", "--aspect", "16:9"]
    print(name, flush=True)
    result = run_pair(args, environ=env, ready=lambda logs: direct_games_done(logs, 1, replays=True))
    logs, final = [], []
    for seat in (1, 2):
        side = folder / f"p{seat}"
        log = (side / "port.log").read_text(errors="replace")
        (artifacts / f"{name}-p{seat}.log").write_text(log, encoding="utf-8")
        logs.append(log)
    assert result == 0, f"{name}: Direct pair failed"
    for seat, log in enumerate(logs, 1):
        stats = parse_log(folder / f"p{seat}/port.log")
        assert stats["rollbacks"] > 0 and stats["compared"] > 0 and stats["mismatched"] == 0, stats
        assert "rng 00006C83" in stats["setup"], stats["setup"]
        terminal, = re.findall(r"online: match over at frame (\d+)", log)
        states = dict(re.findall(r"state f (\d+) (sum [^\r\n]+)", log))
        frame = str(int(terminal) - 1)
        assert frame in states, (name, seat, frame, max(map(int, states), default=0))
        state = states[frame]
        final.append((frame, sha(state.encode())))
        denied = log.count("[effect pool] generator allocation denied at 4/4")
        assert bool(denied) == pressure, (name, seat, denied)
        print(f"P{seat}: {stats['rollbacks']} rollbacks, {stats['compared']} checks, 0 mismatches, "
              f"terminal frame {frame} digest {final[-1][1]}, generator denials {denied}")
    assert final[0] == final[1], (name, final)

    if staged[0]:
        for seat, log in enumerate(logs, 1):
            local_shine = seat == 1 or show[seat - 1]
            if local_shine:
                assert draws(log, "EfFxData.dat", 0, 1, "pick", {0x1C1F0, 0x1C71C, 0x1C748, 0x1C774, 0x1CF00}, True)
                assert draws(log, "PlFx.dat", 2, 1, "pick", {82144}, True)
                assert draws(log, "PlFx.dat", 2, 2, "Standard", {82144}, True)
            else:
                assert "[effect draw] EfFxData.dat" not in log
            for port in (1, 2):
                expect = "pick" if port == seat or show[seat - 1] else "Standard"
                assert draws(log, "PlFx.dat", 2, port, expect, {0x13E00, 0x13EA0, 0x13F40}, True), (name, seat, port, expect)
            # P1's Shine is stock values only: it crosses as a typed message, so its post (first) is never fetched.
            direct = "opponent effects: port 1 direct EfFxData.dat / Shine" in log
            assert direct == (seat == 2 and bool(show[1])) and (show[seat - 1] or "opponent effects:" not in log), (name, seat)
            cache = folder / f"p{seat}/OpponentSkins"
            expected = {f"{ref['sha256']}.skin" for ref in origins[2 - seat][seat == 2:]} if show[seat - 1] else set()
            stored = {f.name for f in cache.glob("*.skin")}
            assert stored == expected, (name, seat, sorted(stored), sorted(expected))
            for cached in cache.glob("*.skin"):
                assert sha(cached.read_bytes()) == cached.stem
    else:
        assert all("[effect draw]" not in log for log in logs)

    if capture:
        frames = []
        for seat in (1, 2):
            shot = next((p for p in sorted((folder / f"p{seat}").glob("match_*.ppm"))
                         if laser_before_crossing(p)), None)
            assert shot, f"P{seat}: cyan and green lasers must leave the correct sides"
            frames.append(shot)
        png(artifacts / "01-direct-peer-effect-picks.png", *frames)
    return final[0]


def main():
    disc = require_disc(sys.argv[1])
    fixture = os.environ.get("MU_FX_SLOTS_DIR")
    if disc is None or not fixture:
        print("skipped: requires the NTSC 1.02 disc and MU_FX_SLOTS_DIR")
        return SKIP
    exe, iso, dll = disc
    started = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="mu-effect-peer-") as temp:
        root = Path(temp)
        artifacts = Path(os.environ.get("MU_GAME_ARTIFACTS", root / "artifacts"))
        artifacts.mkdir(exist_ok=True)
        staged, files, origins = fixtures(root, iso, Path(fixture))
        source = ((origins[0], origins[1], origins[1]), (origins[2],))
        site_port = port_base(4)
        env = fresh_env("MELEE_TEST_", "SLIPPI_", "QUAD_SLOT", **OFFLINE_STUBS, MELEE_GAME_DLL=str(dll),
                        MELEE_TEST_TRACE_EFFECT_PICKS="1", MELEE_TEST_SCRIPT_PAD_FRAMES="1",
                        MELEE_TEST_ONLINE_RNG_OFFSET="0x6C83",
                        MELEE_TRACE_P2P_PADS="1", MELEE_ONLINE_TEST_TIMER="7")
        env["MELEE_TEST_MOD_BROWSER_API"] = f"http://127.0.0.1:{site_port}/api/public/v1"
        command = [sys.executable, "-B", str(ROOT / "tools/skin_fetch_standin.py"), str(site_port),
                   *(f"{o['mod']}:{o['file']}:{path}" for o, path in zip(origins, files))]
        pad = inputs(root)
        with (artifacts / "site.log").open("w") as requests, subprocess.Popen(
                command, stdout=requests, stderr=subprocess.STDOUT) as site:
            try:
                wait_for_site(site, site_port)
                def case(name, parts, refs, **options):
                    return play(exe, iso, root, artifacts, name, pad, parts, refs, env, **options)

                retail = case("retail", ((), ()), ((), ()))
                assert case("both-on", staged, source) == retail
                assert case("one-off", staged, source, show=(0, 1)) == retail
                pressure = case("pressure-retail", ((), ()), ((), ()), pressure=True)
                assert case("pressure-modded", staged, source, pressure=True) == pressure
            finally:
                site.terminate()
    elapsed = time.monotonic() - started
    assert elapsed < 120 * COVERAGE_TIMEOUT_FACTOR, elapsed
    print(f"PASS: Direct visibility, terminal state parity and generator exhaustion in {elapsed:.1f}s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
