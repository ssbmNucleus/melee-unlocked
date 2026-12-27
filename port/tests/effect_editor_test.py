"""Use the release Particles menu and share an editor save over loopback Direct."""
# SPDX-License-Identifier: GPL-3.0-or-later
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile

from game_launch import OFFLINE_STUBS, fresh_env, port_base, require_disc
from agent_launch import launch_agent
from menu_archive_behavior_test import MODS, manage, pads


def run(folder, script, frames, name, extra=(), enabled=1):
    folder.mkdir(exist_ok=True)
    (folder / "user").mkdir(exist_ok=True)
    (folder / "user/user.json").write_text(json.dumps(dict(uid="local223", displayName="FX",
                                            connectCode="FX#223", playKey="fixture-only")))
    (folder / "settings.ini").write_text(f"modsparticles {enabled}\nopponentskins 1\nstartup 0\ndiscordon 0\nvolume 0\n")
    (folder / "input.txt").write_text(script)
    with launch_agent(exe, iso, folder, timeout=160, env=env, cwd=folder,
                      extra=["--load-settings", "--fast", "--script", "input.txt", "--frames", str(frames),
                             "--window", "1024x768", "--backend", "d3d11", *extra]) as game:
        status = game.wait()
    shutil.copyfile(folder / "port.log", artifacts / (name + ".log"))
    assert not game.timed_out and status == 0, (name, status)
    return (folder / "port.log").read_text(errors="replace")


def down(t, n):
    return [(t + i * 28, "DD") for i in range(n)]


def save(start, pair):
    folder = root / "create"
    steps = start + [(1100, "X"), (1170, "A"), *down(1310, 7), (1560, "A"), (1720, "A"), (1900, "R"),
                     (2030, "DD"), (2090, "A"), (2240, "R"), (2370, "Z"), (2520, "B"),
                     *down(2650, 5), (2860, "R"), (2950, "A"), (3180, "B"), (3290, "B"), (3400, "B")]
    log = run(folder, pads(steps), 3570, "create", ["--headless"] if pair else
              ["--capture", "step.ppm", "--capture-every", "128"])
    if not pair:
        # Below the swatches, the isolated bird changes from Ice to Mint.
        # Z restores the other blue layers without losing the green bird.
        for frame, expected in [(2176, (False, True)), (2304, (True, False)), (2432, (True, True))]:
            pixels = (folder / f"step_{frame:05}.ppm").read_bytes().split(b"\n", 3)[3]
            green = blue = 0
            for y in range(450, 590):
                row = pixels[3 * (1024 * y + 350):3 * (1024 * y + 670)]
                for r, g, b in zip(row[::3], row[1::3], row[2::3]):
                    green += g > max(r, b) + 30
                    blue += b > max(r, g) + 30
            assert (green > 500, blue > 500) == expected, (frame, green, blue)
    assert "list: fighter Create effect" in log and "list: fighter Captain Falcon" in log
    assert "list: fighter Falcon Punch" in log
    state = json.loads((folder / "CosmeticMods/state.json").read_text())
    asset, = state["catalog"]["assets"]
    assert asset["name"] == "Captain Falcon Falcon Punch 1", asset["name"]
    assert (asset["target_path"], asset["costume"]) == ("EfCaData.dat", "Falcon Punch")
    picks = state["profile"]["effect_picks"]["EfCaData.dat"]["Falcon Punch"]
    assert picks[:2] == [{"online": True}, {}] and picks[3:] == [{}, {}]
    assert set(picks[2].values()) == {asset["id"]}
    return folder


def scrolling_grid(start):
    from effect_owner_test import fox_parts, stage_profile
    from companion_texture_diagnostic import read_disc_file
    fixture = root / "grid-fixture"
    (fixture / "real-files").mkdir(parents=True)
    (fixture / "real-files/17101.dat").write_bytes(read_disc_file(Path(iso), "EfFxData.dat"))
    folder = root / "grid"
    # Two article parts, two bank parts and the remaining stock moves exceed
    # the viewport. Wrap up to the last row and back to the saved Laser.
    stage_profile(folder, fox_parts(iso, fixture), 1)
    path = folder / "CosmeticMods/state.json"
    saved = json.loads(path.read_text())["profile"]["effect_picks"]
    steps = start + [(1280, "DU"), (1550, "DD"), (1750, "Z")]
    run(folder, pads(steps), 2050, "scroll", ["--capture", "grid.ppm", "--capture-every", "120"])
    def pixels(frame):
        _, size, _, data = (folder / f"grid_{frame:05}.ppm").read_bytes().split(b"\n", 3)
        w, h = map(int, size.split())
        return [data[y*w*3:(y+1)*w*3] for y in range(h)]

    def region(frame, x, y, w, h):
        return b"".join(line[3*x:3*(x+w)] for line in pixels(frame)[y:y+h])

    # Compare the five grid rows, excluding the animated preview and frame.
    grid = lambda frame: region(frame, 206, 207, 666, 232)
    assert grid(1200) != grid(1440) and grid(1200) == grid(1680)
    assert region(1680, 365, 210, 95, 43) != region(1920, 365, 210, 95, 43)
    assert region(1680, 466, 210, 398, 43) == region(1920, 466, 210, 398, 43)
    assert region(1680, 208, 258, 655, 173) == region(1920, 208, 258, 655, 173)
    saved["PlFx.dat"]["Laser"][0] = dict(saved["PlFx.dat"]["Laser"][1], online=True)
    saved["PlFx.dat"]["Laser"][1] = {}
    assert json.loads(path.read_text())["profile"]["effect_picks"] == saved
    expected = grid(1920)
    run(folder, pads(start), 1370, "restart", ["--capture", "grid.ppm", "--capture-every", "120"])
    assert grid(1200) == expected, "the saved grid must survive a process restart"


def gallery(start):
    scrolling_grid(start)
    folder = save(start, False)
    # Reopen Captain Falcon for P2 and toggle the saved pick through Standard.
    pick = start + [(1190, "DR"), (1310, "A")]
    for name, enabled in [("off", False), ("on", True)]:
        steps = pick + [(1400, "DR" if enabled else "DL"), (1550, "A")]
        run(folder, pads(steps), 1850, name, ["--headless"])
        state = json.loads((folder / "CosmeticMods/state.json").read_text())
        assert bool(state["profile"]["effect_picks"]["EfCaData.dat"]["Falcon Punch"][2]) == enabled
    remove = start + [(1110, "X")] + down(1190, 1) + [(1320, "A"), (1510, "A"), (1710, "A"), (1890, "A")]
    run(folder, pads(remove), 2250, "remove", ["--headless"])
    state = json.loads((folder / "CosmeticMods/state.json").read_text())
    assert not state["catalog"]["assets"]
    disabled = run(root / "disabled", pads(MODS + [(640, "DD"), (700, "A")]), 850, "disabled", ["--headless"], 0)
    assert "Particles" not in re.search(r"mods menu: categories: (.+?) on\b", disabled)[1]


def laser(start, seat):
    from css_shield_picker_test import png
    folder = root / f"laser{seat}"
    steps = start + [(1100, "X"), (1170, "A"), *down(1310, 11 - seat), (1690, "A"), *down(1820, 4), (2030, "A"),
                     (2160, "R" if seat == 1 else "L"), (2240, "DD"), (2300, "A"), (2480, "Z"),
                     (2650, "B"), *down(2770, 2)]
    if seat == 2:
        steps.append((2900, "R"))
    extra = ["--capture", "beam.ppm", "--capture-frame", "2400"] if seat == 1 else ["--headless"]
    run(folder, pads(steps + [(3010, "A")]), 3330, folder.name, extra)
    if seat == 1:
        png(artifacts / "laser.png", folder / "beam.ppm")
    file = "PlFx.dat" if seat == 1 else "PlFc.dat"
    state = json.loads((folder / "CosmeticMods/state.json").read_text())
    asset, = state["catalog"]["assets"]
    assert state["profile"]["effect_picks"][file]["Laser"][seat] == {"model": asset["id"]}
    return folder


def direct(start):
    def online(folder):
        # Assign the editor save to Online and turn its offline cell off.
        state_file = folder / "CosmeticMods/state.json"
        asset, = json.loads(state_file.read_text())["catalog"]["assets"]
        seat = 1 if asset["target_path"] == "PlFx.dat" else 2
        steps = start + [(1150, "DL"), (1250, "A"), (1350, "DR"), (1450, "A"), (1550, "DR")]
        if seat == 2:
            steps.append((1650, "DR"))
        run(folder, pads(steps + [(1750, "Z")]), 2040, folder.name + "-online", ["--headless"])
        picks = json.loads(state_file.read_text())["profile"]["effect_picks"][asset["target_path"]][asset["costume"]]
        assert asset["id"] in picks[0].values() and picks[1:] == [{}] * 4
        return folder

    match(root, [None, online(save(start, True))], [0, 0])
    match(root / "lasers", [online(laser(start, 1)), online(laser(start, 2))], [2, 20])


def match(folder, owners, fighters):
    from effect_owner_test import draws
    from online_quad import direct_games_done, main, parse_log
    folder.mkdir(exist_ok=True)
    pad = folder / "move.txt"
    pad.write_text("@match\n170 B\n173\n")
    env.update(MELEE_TEST_TRACE_EFFECT_PICKS="1", MELEE_TEST_SCRIPT_PAD_FRAMES="1",
               MELEE_TEST_ONLINE_RNG_OFFSET="0x6C83", MELEE_TRACE_P2P_PADS="1", MELEE_ONLINE_TEST_TIMER="7")
    sides = [folder / "p1", folder / "p2"]
    for i, side in enumerate(sides):
        side.mkdir()
        if owners[i]:
            shutil.copytree(owners[i] / "CosmeticMods", side / "CosmeticMods")
        shutil.copyfile(owners[1] / "settings.ini", side / "settings.ini")
        env[f"QUAD_SLOT{i}_CWD"] = str(side)
        env[f"QUAD_SLOT{i}_EXTRA"] = f"--online-test direct:{fighters[i]}:{i}"
    args = ["--slippi-direct", "--engines", str(exe), "--scripts", str(pad), "--iso", iso,
            "--base-port", str(port_base()), "--out", str(folder), "--frames", "1600", "--timeout", "65",
            "--lag-ms", "45", "--stagger", "0.05", "--extra", "--load-settings", "--fighters-dir", "none",
            "--input-delay", "0", "--rng-seed", "0x12345678", "--test-stage", "32", "--backend", "d3d12",
            "--window", "960x540", "--aspect", "16:9"]
    result = main(args, environ=env, ready=lambda logs: direct_games_done(logs, 1, replays=True))
    for side in sides:
        prefix = "laser-" if fighters[0] else ""
        shutil.copyfile(side / "port.log", artifacts / (prefix + side.name + ".log"))
    assert result == 0
    final = []
    for i, side in enumerate(sides):
        log = (side / "port.log").read_text(errors="replace")
        stats = parse_log(side / "port.log")
        print(side.name, stats["compared"], "compared,", stats["rollbacks"], "rollbacks,", stats["mismatched"], "mismatched")
        assert stats["compared"] > 0 and stats["rollbacks"] > 0 and stats["mismatched"] == 0
        if fighters[0]:
            for port, file, first in [(1, "PlFx.dat", 0x13E00), (2, "PlFc.dat", 0x13420)]:
                assert (f"opponent effects: port {port} direct {file} / Laser" in log) == (port != i + 1)
                for offset in (first, first + 160, first + 320, first + 480):
                    assert draws(log, file, 2, port, "pick", {offset}), (side.name, file, offset)
        else:
            assert ("opponent effects: port 2 direct EfCaData.dat / Falcon Punch" in log) == (i == 0)
            assert any(draws(log, "EfCaData.dat", kind, 2, "pick") for kind in (0, 1, 2))
            assert "[particle color draw] port=2" in log
        end, = re.findall(r"online: match over at frame (\d+)", log)
        states = dict(re.findall(r"state f (\d+) (sum [^\r\n]+)", log))
        final.append((end, states[str(int(end)-1)]))
    assert final[0] == final[1]


if __name__ == "__main__":
    disc = require_disc(sys.argv[1])
    if not disc:
        sys.exit(77)
    exe, iso, dll = disc
    env = fresh_env("MELEE_TEST_", "SLIPPI_", "QUAD_SLOT", **OFFLINE_STUBS,
                    MELEE_GAME_DLL=str(dll), MELEE_AGENT_COPY="1", MELEE_NO_GC_ADAPTER="1")
    with tempfile.TemporaryDirectory(prefix="effect-editor-") as tmp:
        root = Path(tmp)
        artifacts = Path(os.environ.get("MU_GAME_ARTIFACTS", root / "artifacts"))
        artifacts.mkdir(exist_ok=True)
        probe = MODS + [(680, "A"), (760, "DD"), (820, "DD"), (1000, "A"), *down(1200, 11),
                        (1640, "A"), (2220, "A")]
        log = run(root / "probe", pads(probe), 2680, "probe", ["--headless"])
        assert "get more for Fox" in log.partition("fighter Fox")[2], "empty fighter opens its own Browse list"
        start = manage(log, "Particles")
        {"gallery": gallery, "pair": direct}[sys.argv[2]](start)
