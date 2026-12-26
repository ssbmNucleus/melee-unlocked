"""Record reproducible offline Vulkan draws and package startup recipes."""
# SPDX-License-Identifier: GPL-2.0-or-later
import argparse
from dataclasses import dataclass
import os
from pathlib import Path
import re
import shutil
import tempfile
import time

from agent_launch import launch_agent, run_path
from build_vulkan_seed import collect, compile_glslang, pack

ROOT = Path(__file__).resolve().parents[1]
VS_MENU = ROOT / "port/tests/fixtures/digest_vs.txt"
# External IDs (melee/gr/stage.c). 21 is the unused Akaneia slot and 26 is
# another single-player configuration of Icicle Mountain.
VS_STAGES = tuple(stage for stage in range(2, 33) if stage not in (21, 26))
COSTUMES = (6, 5, 4, 4, 6, 4, 5, 4, 5, 5, 4, 4, 5, 4, 4, 5, 5, 6, 5, 5, 4, 5, 5, 5, 4, 5)
PROFILES = {"native": ("4:3", 1, "640x480"), "wide": ("16:9", 4, "854x480")}
OFFLINE = {
    "MELEE_TEST_MOD_BROWSER_API": "http://127.0.0.1:1/api/public/v1",
    "MELEE_TEST_LOBBY_API": "http://127.0.0.1:1",
    "MELEE_TEST_MM_HOST": "127.0.0.1:1",
    "MELEE_NO_GC_ADAPTER": "1",
    "SDL_VIDEO_HIGHDPI_DISABLED": "1",
    "MELEE_TEST_VK_PIPELINE_TRACE": "1",
}


@dataclass(frozen=True)
class Case:
    name: str
    stage: int
    players: tuple[int, ...]
    frames: int = 1200
    menus: bool = False
    teams: int = 0
    costumes: tuple[int, ...] = ()
    mode: str = "vs"
    items: tuple[int, ...] = ()
    seed: str = "0x12345678"


def recording_cases():
    yield Case("menus", 31, (8, 5), 2200, menus=True)
    yield Case("cold-start-regression", 31, (11, 13), 1654, menus=True, mode="regression")
    for index, stage in enumerate(VS_STAGES):
        first = (index * 2) % 26
        yield Case(f"stage-{stage:02}", stage, (first, first + 1))
    for index in range(0, 26, 2):
        yield Case(f"blast-{index:02}", 32, (index, index + 1), 2220, mode="blast")
        yield Case(f"combat-{index:02}", 32, (index, index + 1), 3420, mode="combat")
    # Alternate costume materials can change GX state. Draw every costume even if it
    # ultimately shares a recipe. Group unrelated characters to keep all models visible.
    for color in range(1, max(COSTUMES)):
        roster = [kind for kind, count in enumerate(COSTUMES) if color < count]
        for at in range(0, len(roster), 4):
            group = roster[at:at + 4]
            colors = [color] * len(group)
            if len(group) == 1:
                group.append(8)
                colors.append(0)
            yield Case(f"costume-{color}-{at:02}", 32, tuple(group), 480, costumes=tuple(colors))
    yield Case("teams", 31, (12, 14, 18, 19), teams=2, costumes=(0, 3, 2, 2))
    yield Case("teams-green", 31, (12, 14, 18, 19), teams=3, costumes=(0, 3, 2, 3))
    yield Case("three-players", 32, (4, 20, 22))
    # More exchanges at close range than the move fixtures, which isolate each fighter's effects.
    for index in range(0, 26, 4):
        group = tuple(range(index, min(index + 4, 26)))
        yield Case(f"sparring-{index:02}", 31 if index % 8 else 32, group, 3000, mode="sparring")
    yield Case("sparring-electric", 32, (11, 13, 24, 10), 4800, mode="sparring")
    yield Case("results", 31, (24, 11), 1450, mode="results")
    for mode in ("training", "targets", "home-run"):
        yield Case(mode, 32, (), 2300, menus=True, mode=mode)
    yield Case("replay", 31, (), 800, mode="replay")
    for first in range(0, 35, 5):
        yield Case(f"items-{first:02}", 32, (8, 2), 1800, items=tuple(range(first, first + 5)))
    # Ditto has an unused entry in the disc's ordinary Poké Ball selection.
    for first in range(0xA1, 0xBF, 5):
        kinds = tuple(kind for kind in range(first, min(first + 5, 0xBF)) if kind != 0xB4)
        yield Case(f"pokemon-{first:02x}", 32, (8, 2), 1840, items=kinds)
    # Stadium has four forms. It may repeat a form in any particular time window.
    for index, seed in enumerate(("0x12345678", "0x51a27e")):
        yield Case(f"hazard-03-{index}", 3, (15, 17), 28000, mode="stadium", seed=seed)
    for stage in (6, 9, 11, 15, 20, 25):
        yield Case(f"hazard-{stage:02}", stage, (15, 17), 7200)
    # Rotate four active fighters through each stage so stage light and fog state,
    # fighter materials, hit effects, and camera visibility are sampled together.
    # A stride coprime with the roster size avoids recording the same groups here
    # as in the individual move, costume, and neutral stage fixtures.
    for index, stage in enumerate(VS_STAGES):
        for rotation in range(3):
            first = (index + 4 * rotation) % len(COSTUMES)
            roster = tuple((7 * (first + slot)) % len(COSTUMES) for slot in range(4))
            yield Case(f"stage-combat-{stage:02}-{rotation}", stage, roster, 1500, mode="sparring",
                       seed=f"{0x12345678 + 3 * index + rotation:#x}")


def moves(players):
    # Script time starts with VS, including Ready. Stagger inputs so projectiles,
    # transformations, and shield effects are more likely to be drawn in full.
    events = [(1090, "START"), (1092, ""), (1140, "START"), (1142, "")]
    for port in range(1, players + 1):
        port_arg = f"p={port}"
        events.append((0, port_arg))
        inward = 127 if port % 2 else -127
        for frame, duration, buttons in (
            (120, 3, "B"), (225, 3, f"B sx={inward}"), (340, 3, "B sy=127"),
            (465, 3, "B sy=-127"), (595, 35, "L"), (670, 22, f"sx={inward}"),
            (695, 3, "Z"), (703, 5, "sy=127"), (780, 4, "Y"),
            (804, 3, "B"), (895, 150, f"sx={-inward}"),
        ):
            at = frame + 8 * (port - 1)
            events.extend([(at, f"{port_arg} {buttons}"), (at + duration, port_arg)])
    yield "@match"
    for at, buttons in sorted(events):
        yield f"{at} {buttons}".rstrip()


def script(case, fixture):
    def taps(steps):
        return "".join(f"{frame} {button}\n{frame + 6}\n" for frame, button in steps)

    if case.mode == "regression":
        return VS_MENU.read_text(encoding="utf-8")
    if case.mode == "replay":
        return "0\n"
    if case.mode == "training":
        return taps([(150, "B"), (260, "B"), (410, "A"), (550, "DU"), (620, "A"), (810, "A"),
                     (930, "START"), (1200, "A"), (1530, "START")]) + "@scene 0x1C:2\n" + taps([(145, "START")])
    if case.mode in ("targets", "home-run"):
        steps = [(150, "B"), (260, "B"), (410, "A"), (560, "A"), (740, "B"),
                 (875, "DD"), (950, "DD"), (1025, "DD"), (1100, "A")]
        if case.mode == "home-run":
            steps.append((1220, "DD"))
        return taps(steps + [(1330, "A"), (1540, "A"), (1740, "START"), (1950, "START")])
    # Long stage runs keep all controllers neutral so the match can continue.
    neutral = case.items or case.costumes or case.mode != "vs" or case.name.startswith("hazard-")
    if neutral:
        gameplay = "@match\n" + "\n".join(f"0 p={port}" for port in range(1, len(case.players) + 1))
    else:
        gameplay = "\n".join(moves(len(case.players)))
    return (fixture if case.menus else "") + gameplay + "\n"


def match_spec(case):
    if case.mode == "regression":
        return "31:11:13/c7"
    colors = case.costumes or (0,) * len(case.players)
    control = "/c9" if case.mode == "sparring" else ""
    return ":".join([str(case.stage), *(f"{kind}/x{color}{control}" for kind, color in zip(case.players, colors, strict=True))])


def record(args, case, profile, sys_dir, fixture):
    out = args.work / profile / case.name
    out.mkdir(parents=True)
    script_path = out / "input.txt"
    script_path.write_text(script(case, fixture), encoding="utf-8")
    (out / "settings.ini").write_text("discordon 0\nvsync 0\nvsyncchoice 1\n", encoding="utf-8")
    shape, scale, window = PROFILES[profile]
    opts = ["--backend", "vulkan", "--window", window, "--aspect", shape, "--scale", str(scale),
            "--shader-cache", str(out / "shaders"), "--sysgen-data-dir", str(args.work / "sysgen"),
            "--replay-dir", str(out / "replays"), "--script", str(script_path),
            "--load-settings", "--fighters-dir", "none", "--rng-seed", case.seed,
            "--time-base", "1", "--frames", str(case.frames)]
    if case.players:
        opts.extend(("--match", match_spec(case)))
    if case.players and not case.menus:
        opts.append("--boot-match")
    if not args.paced:
        opts.append("--fast")
    env = {key: value for key, value in os.environ.items()
           if not key.upper().startswith(("MELEE_TEST_", "SLIPPI_", "MU_AGENT_TEST_BACKEND",
                                          "MELEE_GAME_DLL", "MELEE_SOURCE_RECORD"))}
    env.update(OFFLINE, MELEE_MACHINE_CACHE_DIR=str(args.work / "machine-cache"))
    env["MELEE_TEST_VK_SHADER_SOURCES"] = str(args.work / "sources")
    if case.teams:
        env["MELEE_TEST_BOOT_MATCH_TEAMS"] = str(case.teams)
    if case.mode in ("training", "targets", "home-run"):
        env.update(MELEE_TEST_CSS_CHAR="2", MELEE_TEST_PRACTICE_TOOLS="0A")
    if case.mode == "results":
        env["MELEE_TEST_CPU_FALL"] = "155"
        opts.append("--record-native")
    if case.mode == "stadium":
        env["MELEE_TEST_RECIPE_STADIUM"] = "1"
        opts.append("--record-native")
    if case.mode == "replay":
        replay, = (out.parent / "results").rglob("*.slp")
        opts.extend(("--replay", str(replay), "--threaded-renderer", "--pc-settings"))
        env["MELEE_TEST_REPLAY_CONTROLS"] = "pause@165:230"
    if case.mode == "blast":
        env["MELEE_TEST_RECIPE_BLAST_ZONES"] = "1"
    if case.mode == "combat":
        env["MELEE_TEST_RECIPE_COMBAT"] = "1"
    if case.items:
        env["MELEE_TEST_RECIPE_ITEMS"] = ",".join(map(str, case.items))
    started = time.monotonic()
    with launch_agent(args.exe, args.iso, out, timeout=args.timeout, extra=opts, env=env,
                      sys_dir=sys_dir, use_shared_caches=False) as game:
        code = game.wait()
        if code or game.timed_out:
            raise RuntimeError(f"{out}: client exit {code}, timeout {game.timed_out}")
    log = (out / "port.log").read_text(encoding="utf-8", errors="replace")
    cache = out / "shaders/vulkan-v1"
    if not re.search(r"^vulkan: .+, internal resolution EFB x", log, re.M):
        raise RuntimeError(f"{out}: Vulkan renderer unavailable")
    scenes = {"results": ("02", "04"), "training": ("1C", "02"), "targets": ("0F", "01"),
              "home-run": ("20", "01"), "replay": ("0E", "01")}
    major, minor = scenes.get(case.mode, ("02", "02"))
    if not re.search(fr"^scene: major {major} minor {minor}", log, re.M | re.I) or not (cache / "vk_recipes.bin").is_file():
        raise RuntimeError(f"{out}: scene {major}:{minor} or recipe recording was not reached")
    spawned = {int(kind) for kind in re.findall(r"recipe item kind=(\d+)", log)}
    if missing := set(case.items) - spawned:
        raise RuntimeError(f"{out}: missing item spawns {sorted(missing)}")
    if case.mode == "blast":
        kills = set(re.findall(r"recipe KO port=(\d+) side=(\w+) state=\d+", log))
        expected = {(str(port), side) for port in (1, 2) for side in ("left", "right", "bottom", "top")}
        if missing := expected - kills:
            raise RuntimeError(f"{out}: missing blast-zone KOs {sorted(missing)}")
    if case.mode == "combat":
        moves_seen = set(re.findall(r"recipe action port=(\d+) action=(\d+) state=\d+", log))
        expected = {(str(port), str(action)) for port in (1, 2) for action in range(9)}
        if missing := expected - moves_seen:
            raise RuntimeError(f"{out}: missing combat actions {sorted(missing)}")
    forms = {int(kind) for kind in re.findall(r"recipe stadium form=(\d+)", log)}
    if forms:
        print(f"{profile}/{case.name} Stadium form IDs {sorted(forms)}", flush=True)
    print(f"{profile}/{case.name} {match_spec(case)} {time.monotonic() - started:.1f}s", flush=True)
    return cache, forms


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("exe", "iso", "sys", "work", "output"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    parser.add_argument("--profile", choices=PROFILES, action="append")
    parser.add_argument("--case", action="append", help="record just the named case (repeatable)")
    parser.add_argument("--timeout", type=float, default=360)
    parser.add_argument("--paced", action="store_true", help="use real-time rendering during collection")
    parser.add_argument("--glslang", type=Path, help="also compile a glslang seed from the recorded HLSL")
    args = parser.parse_args()
    if args.glslang and args.output.name.lower() == "vulkan-glslang.seed":
        parser.error("--output must name the DXC seed when --glslang is supplied")
    args.work = run_path(args.work.parent, args.work.name)
    args.work.mkdir(parents=True, exist_ok=False)
    (args.work / "sources").mkdir()
    sys_dir = args.work / "game-data/Sys"
    shutil.copytree(args.sys, sys_dir, ignore=shutil.ignore_patterns("vulkan-*.seed"))
    for folder in ("deltas", "TM"):
        sibling = args.sys.parent / folder
        if sibling.is_dir():
            shutil.copytree(sibling, sys_dir.parent / folder)
    fixture = VS_MENU.read_text(encoding="utf-8").split("@match\n", 1)[0]
    cases = {case.name: case for case in recording_cases()}
    if args.case and any(name not in cases for name in args.case):
        parser.error(f"--case must name one of {', '.join(cases)}")
    caches, failures = [], []
    for profile in args.profile or PROFILES:
        forms = set()
        for name in args.case or cases:
            try:
                cache, seen = record(args, cases[name], profile, sys_dir, fixture)
                caches.append(cache)
                forms.update(seen)
            except (RuntimeError, ValueError) as error:
                failures.append(f"{profile}/{name}")
                print(error, flush=True)
        if not args.case and (missing := {3, 4, 6, 9} - forms):
            failures.append(f"{profile} Stadium form IDs {sorted(missing)}")
    if failures:
        raise SystemExit(f"Collection is incomplete: {', '.join(failures)}")
    pipelines, shaders = collect(caches)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="vulkan-seed-", dir=args.output.parent) as tmp:
        primary = Path(tmp) / args.output.name
        pack(pipelines, shaders, primary)
        if args.glslang:
            alternate = Path(tmp) / "vulkan-glslang.seed"
            pack(pipelines, shaders, alternate, lambda shader: compile_glslang(args.glslang, args.work / "sources", shader))
            alternate.replace(args.output.with_name(alternate.name))
        primary.replace(args.output)


if __name__ == "__main__":
    main()
