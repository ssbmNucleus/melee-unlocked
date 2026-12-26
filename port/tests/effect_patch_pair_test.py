"""Two Foxes use the real Shine and Laser ring parts with the site unreachable."""
# SPDX-License-Identifier: GPL-2.0-or-later

import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import tempfile

from css_shield_picker_test import png
from effect_owner_test import draws, stage_profile
from effect_peer_test import inputs, sha, stage
from game_launch import OFFLINE_STUBS, ROOT, SKIP, fresh_env, port_base, require_disc
from online_quad import direct_games_done, main as run_pair, parse_log
from skin_rematch_test import wait_for_site
from companion_texture_diagnostic import read_disc_file


def blue_parts(iso, original):
    stock = read_disc_file(Path(iso), "EfFxData.dat")
    assert len(stock) == len(original) and stock[:32] == original[:32]
    # DAT 17101's isolated Shine flag bytes. All its other changes belong to Laser ring.
    shine_offsets = {32 + offset for offset in (0x1C208, 0x1C36C, 0x1C3AD, 0x1C78C, 0x1CA2C,
                                                0x1CAAD, 0x1CAED, 0x1CF18, 0x1CFEC, 0x1D02D)}
    changes = {i for i, (a, b) in enumerate(zip(stock, original)) if a != b}
    assert shine_offsets <= changes and len(changes - shine_offsets) == 11
    for name, positions in (("Shine", shine_offsets), ("Laser ring", changes - shine_offsets)):
        data = bytearray(stock)
        for i in positions:
            data[i] = original[i]
        yield ("EfFxData.dat", "Fox", name, "color", data)


def play(exe, iso, root, artifacts, env, pad, name, parts, origin, *, owner=0, show=(1, 1),
         particles=(1, 1), capture=False, legacy=False, previous=None):
    folder = root / name
    env = dict(env)
    if legacy:
        env["QUAD_SLOT1_ENV"] = (f"MELEE_GAME_DLL={previous.with_name('melee_game.dll')}" if previous else
                                 "MELEE_TEST_WEBSITE_EFFECTS=1")
    for seat in (1, 2):
        side = folder / f"p{seat}"
        if owner == seat == 2:
            stage_profile(side, parts, seat)  # A value-only pick with no website post metadata.
        else:
            stage(side, parts if seat == owner else (), seat, (origin,) * len(parts) if seat == owner else (), show[seat - 1])
        (side / "settings.ini").write_text(f"modsparticles {particles[seat - 1]}\nopponentskins {show[seat - 1]}\ndiscordon 0\n")
        env[f"QUAD_SLOT{seat - 1}_CWD"] = str(side)
        options = f"--online-test direct:2:{seat - 1}"
        if capture:
            options += " --capture match.ppm --capture-burst 90"
            # Render frames start at GO. The script's online input frames also
            # count the intro, so the first move at input frame 150 draws near 30.
            env["MELEE_TEST_CAPTURE_MATCH_FRAME"] = "24"
        env[f"QUAD_SLOT{seat - 1}_EXTRA"] = options
    engines = f"{exe},{previous}" if previous else str(exe)
    args = ["--slippi-direct", "--engines", engines, "--scripts", str(pad), "--iso", iso,
            "--base-port", str(port_base()), "--out", str(folder), "--frames", "1500", "--timeout", "20",
            "--lag-ms", "45", "--stagger", "0.05", "--extra", "--load-settings", "--fighters-dir", "none",
            "--input-delay", "0", "--rng-seed", "0x12345678", "--test-stage", "32", "--backend", "d3d12",
            "--window", "960x540", "--aspect", "16:9"]
    print(name, flush=True)
    result = run_pair(args, environ=env, ready=lambda logs: direct_games_done(logs, 1, replays=True))
    state = []
    captures = []
    for seat in (1, 2):
        side = folder / f"p{seat}"
        log = (side / "port.log").read_text(errors="replace")
        (artifacts / f"{name}-p{seat}.log").write_text(log, encoding="utf-8")
        stats = parse_log(side / "port.log")
        assert result == 0 and stats["rollbacks"] > 0 and stats["compared"] > 0 and stats["mismatched"] == 0, stats
        terminal, = re.findall(r"online: match over at frame (\d+)", log)
        frame = str(int(terminal) - 1)
        states = dict(re.findall(r"state f (\d+) (sum [^\r\n]+)", log))
        state.append((frame, sha(states[frame].encode())))
        print(f"P{seat}: {stats['compared']} checks, {stats['rollbacks']} rollbacks, 0 mismatches, terminal {state[-1]}")
        expects = bool(owner) and (seat == owner or (show[seat - 1] and particles[seat - 1]))
        for name_of_part in ("Shine", "Laser ring"):
            ready = f"opponent effects: port {owner} {'ready' if legacy else 'direct'} EfFxData.dat / {name_of_part}"
            assert (ready in log) == bool(expects and seat != owner), (name, seat, ready)
        if expects:
            assert draws(log, "EfFxData.dat", 0, owner, "pick", {0x1C208, 0x1C36C, 0x1C78C}), (name, seat, "Shine")
            assert draws(log, "EfFxData.dat", 3, owner, "pick"), (name, seat, "Laser ring")
        else:
            assert "[effect draw] EfFxData.dat" not in log, (name, seat)
        cached = {f.name for f in (side / "OpponentSkins").glob("*.skin")}
        assert cached == ({f"{origin['sha256']}.skin"} if legacy and seat == 2 else set()), (name, seat, cached)
        if not legacy:
            assert f"opponent effects: mod {origin['mod']} file {origin['file']}" not in log, (name, seat, "website used")
        captures.append({int(frame): side / file for file, frame in re.findall(r"capture: (match_\d+\.ppm) match frame (\d+)", log)
                         if (side / file).is_file()})
    assert state[0] == state[1], state
    return state[0], captures


def pixels(path):
    return path.read_bytes().split(b"\n", 3)[3]


def picture(artifacts, name, windows, stock, mod):
    # Look only at the scripted move's frames and require the same changed pixels
    # on both clients. Present count may differ, so match by the simulation frame.
    common = stock[0].keys() & mod[0].keys() & mod[1].keys() & windows
    best = None
    for frame in sorted(common):
        paths = mod[0][frame], mod[1][frame], stock[0][frame]
        a, b, c = map(pixels, paths)
        changed = sum(x == y and abs(x - z) > 16 for x, y, z in zip(a, b, c))
        if best is None or changed > best[0]:
            best = changed, frame, paths
    assert best, (name, "no matched frames")
    png(artifacts / f"{name}.png", *best[2])
    assert best[0] >= 30, (name, best)
    print(f"{name}: match frame {best[1]}, {best[0]} matching changed RGB channels")
    return best[1]


def main():
    disc = require_disc(sys.argv[1])
    fixture = os.environ.get("MU_FX_SLOTS_DIR")
    if disc is None or not fixture:
        print("skipped: requires retail 1.02 and the laptop effect fixtures")
        return SKIP
    exe, iso, dll = disc
    post = Path(fixture) / "real-files/17101.dat"
    original = post.read_bytes()
    parts = tuple(blue_parts(iso, original))
    origin = dict(mod=17101, file=17102, sha256=sha(original))
    with tempfile.TemporaryDirectory(prefix="mu-typed-fx-") as temp:
        root = Path(temp)
        artifacts = Path(os.environ.get("MU_GAME_ARTIFACTS", root / "artifacts"))
        artifacts.mkdir(exist_ok=True)
        pad = inputs(root)
        env = fresh_env("MELEE_TEST_", "SLIPPI_", "QUAD_SLOT", **OFFLINE_STUBS, MELEE_GAME_DLL=str(dll),
                        MELEE_TEST_TRACE_EFFECT_PICKS="1", MELEE_TEST_SCRIPT_PAD_FRAMES="1",
                        MELEE_TEST_ONLINE_RNG_OFFSET="0x6C83", MELEE_TRACE_P2P_PADS="1", MELEE_ONLINE_TEST_TIMER="7")
        site_port = port_base(4)
        env["MELEE_TEST_MOD_BROWSER_API"] = f"http://127.0.0.1:{site_port}/api/public/v1"

        def case(name, **options):
            return play(exe, iso, root, artifacts, env, pad, name, parts, origin, **options)

        # Hold the port without listening so the endpoint stays unreachable for the direct cases.
        with socket.socket() as dead_site:
            dead_site.bind(("127.0.0.1", site_port))
            before, standard = case("standard", capture=True)
            after, modded = case("p1-effect", owner=1, capture=True)
            assert after == before
            assert case("p2-effect", owner=2)[0] == before
            assert case("show-off", owner=1, show=(1, 0))[0] == before
            assert case("particles-off", owner=1, particles=(1, 0))[0] == before
        frames = {
            "shine": picture(artifacts, "01-shine", set(range(27, 62)), standard, modded),
            "laser_ring": picture(artifacts, "02-laser-ring", set(range(69, 96)), standard, modded),
        }
        command = [sys.executable, "-B", str(ROOT / "tools/skin_fetch_standin.py"), str(site_port),
                   f"{origin['mod']}:{origin['file']}:{post}"]
        with (artifacts / "site.log").open("w") as requests, subprocess.Popen(
                command, stdout=requests, stderr=subprocess.STDOUT) as site:
            try:
                wait_for_site(site, site_port)
                previous = os.environ.get("MU_EFFECT_PATCH_PREVIOUS_CLIENT")
                if previous:
                    assert case("mixed-build", owner=1, legacy=True, previous=Path(previous))[0] == before
                else:
                    print("Previous build unavailable in the laptop slot. Exercising legacy negotiation instead.")
                    assert case("legacy-capability", owner=1, legacy=True)[0] == before
            finally:
                site.terminate()
        (artifacts / "proof.json").write_text(json.dumps({"terminal": before, "frames": frames,
                                                          "website": "unreachable for direct cases"}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
