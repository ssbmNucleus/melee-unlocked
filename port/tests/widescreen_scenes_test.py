"""Check what the client actually presents outside its authored scene frame."""

from collections import defaultdict
from contextlib import nullcontext
import os
from pathlib import Path
import re
import sys
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile

from frame_replay_test import read_ppm
from game_launch import OFFLINE_STUBS, SKIP, fresh_env, port_base, require_disc
from match_digest_test import HERE, run_game
from menu_archive_site import png
from new_stage_behavior_test import CSS
from vs_codes_test import ONLINE_MODES


HEIGHT = 360
MENU_WIDTH = 480
VS = (2, 2)
RESULTS = (2, 4)
WORLD = {VS, (2, 3), (0x0E, 1), (0x1C, 2), (0x2B, 1)}
MODES = {"4x3": "4:3", "16x9": "16:9", "21x9": "21:9"}
SCENE = re.compile(r"^scene: major (\w+) minor (\w+) \(frame (\d+)\)", re.M)
CAPTURE = re.compile(r"^captured (.*\.ppm) \(sim frame (\d+)\)", re.M)


def pads(steps):
    return "".join(f"{frame} {button}\n{frame + 6}\n" for frame, button in steps)


def side_rows(path, picture_width, fill=b"\0\0\0"):
    width, height, pixels = read_ppm(path)
    assert height == HEIGHT and width >= picture_width, (path, width, height)
    side = (width - picture_width) // 2 * 3
    stride = width * 3
    bar = fill * (side // 3)
    return sum(pixels[y:y + side] != bar or pixels[y + stride - side:y + stride] != bar
               for y in range(0, len(pixels), stride))


def center_pixels(path):
    width, _, pixels = read_ppm(path)
    left = (width - MENU_WIDTH) // 2 * 3
    return b"".join(pixels[y + left:y + left + MENU_WIDTH * 3]
                    for y in range(0, len(pixels), width * 3))


def training_menu_pixels(closed, paused):
    width, _, pixels = read_ppm(closed)
    left = (width - MENU_WIDTH) // 2
    # Final Destination's background here is purple. The closed menu's yellow arrows
    # used to be visible against it in the fifty rows above the left side of the stage.
    edge = (pixels[3 * (width * y + x):3 * (width * y + x) + 3]
            for y in range(50, 100) for x in range(left))
    arrows = sum(r > 175 and g > 120 and b < 65 for r, g, b in edge)
    centered = center_pixels(paused)
    # The "Food" value in the open menu should line up with its 4:3 box at either width.
    ink = [x for y in range(111, 127) for x in range(10, 175)
           if min(centered[3 * (MENU_WIDTH * y + x):3 * (MENU_WIDTH * y + x) + 3]) > 225]
    return arrows, (min(ink), max(ink)) if ink else None


def captures(run):
    log = (run / "port.log").read_text(encoding="utf-8", errors="replace")
    scenes = [(int(frame), (int(major, 16), int(minor, 16))) for major, minor, frame in SCENE.findall(log)]
    assert scenes, run
    by_scene = defaultdict(list)
    for path, frame in CAPTURE.findall(log):
        number = int(frame)
        start, scene = next((entry for entry in reversed(scenes) if entry[0] <= number), (0, (0, 0)))
        by_scene[scene].append((number - start, Path(path)))
    return by_scene


def check(exe, root, archive):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    env = fresh_env("MELEE_TEST_", "SLIPPI_", MELEE_GAME_DLL=str(dll), MELEE_NO_GC_ADAPTER="1",
                    **OFFLINE_STUBS)
    if sys.platform == "darwin":
        env["SDL_VIDEO_HIGHDPI_DISABLED"] = "1"
    vs_menu = (HERE / "fixtures/digest_vs.txt").read_text(encoding="ascii").split("@match\n", 1)[0]
    vs_steps = [(150, "B"), (260, "B"), (410, "DD"), (480, "A")]
    connect_four = "0\n0 p=2\n0 p=3\n0 p=4\n"
    # Pause, quit, open the detailed cards, then turn P2's card to the damage breakdown.
    no_contest = "@matchrt\n" + pads([(130, "START"), (165, "L R A START"), (470, "A")])
    no_contest += "690 p=2 A\n698 p=2\n720 p=2 sy=-127\n750 p=2\n"
    failures = []
    checks = []

    def sweep(name, script_text, expected, frames, args=(), checkpoints=(), fill=b"\0\0\0",
              border_art=None, **extra_env):
        script = root / f"{name}.txt"
        script.write_text(script_text, encoding="ascii")
        result_center = None
        training_item = None
        for label, aspect in MODES.items():
            run = root / name / label
            width = 840 if label == "21x9" else 640
            if name == "watch" and label == "4x3":
                # The Watch controls belong to the host window, so give that window the video aspect.
                width = MENU_WIDTH
            interval = 90 if frames > 3000 else 30
            code = run_game(exe, iso, run, dict(env, **extra_env),
                            ["--backend", "d3d11", "--window", f"{width}x{HEIGHT}", "--aspect", aspect,
                             "--script", str(script), "--frames", str(frames), "--rng-seed", "0x12345678",
                             "--capture", str(run / "frame.ppm"), "--capture-every", str(interval),
                             "--load-settings", *args], border_art=border_art)
            log = run / "port.log"
            if archive:
                archive.write(log, f"{name}/{label}/port.log")
            if code:
                failures.append(f"{name} {label}: client exited {code}")
                continue
            # The Mac build has no custom border decoder. Exercise the same picture bounds
            # with the expected black fallback and verify that the client tried the fixture.
            if border_art is not None and sys.platform == "darwin":
                message = f"border art: {border_art.name} could not be read as a picture; the bars stay black"
                if message not in log.read_text(encoding="utf-8", errors="replace"):
                    failures.append(f"{name} {label}: missing border decoder fallback")
            drawn = captures(run)
            missing = expected - drawn.keys()
            if missing:
                failures.append(f"{name} {label}: missing {sorted(missing)}")
            for scene, shots in sorted(drawn.items()):
                key = f"{scene[0]:02X}-{scene[1]:02X}"
                wide = scene in WORLD and label != "4x3"
                picture_width = (640 if label == "16x9" else 840) if wide else MENU_WIDTH
                outside = max(side_rows(path, picture_width, fill) for _, path in shots)
                if outside:
                    failures.append(f"{name} {label} {key}: scene drawn in the bars ({outside} rows)")
                if wide and not any(side_rows(path, MENU_WIDTH, fill) for _, path in shots):
                    failures.append(f"{name} {label} {key}: match never drew into the widened area")
                ages = (250, 430, 600) if scene == RESULTS else (45,)
                if scene == VS:
                    ages = (45, 100, 145, max(0, shots[-1][0] - 30))
                for age in sorted(set(ages)):
                    _, path = min(shots, key=lambda shot: abs(shot[0] - age))
                    if archive:
                        archive.write(path, f"{name}/{label}/{key}-{age}.ppm")
                    if name == "stock-2" and scene == RESULTS and age == 250:
                        center = center_pixels(path)
                        if label == "4x3":
                            result_center = center
                        elif center != result_center:
                            failures.append(f"{name} {label} {key}: layout differs from 4:3")
                checks.append(f"{name} {label} {key}: {len(shots)} captures, {outside} rows outside {picture_width}px")
            if checkpoints:
                entries = CAPTURE.findall(log.read_text(encoding="utf-8", errors="replace"))
                for tag, at in checkpoints:
                    assert entries, run
                    path, _ = min(entries, key=lambda entry: abs(int(entry[1]) - at))
                    if archive:
                        archive.write(path, f"{name}/{label}/{tag}.ppm")
                    if tag == "lab-pause" and (0x1C, 2) in drawn:
                        _, closed = min(drawn[0x1C, 2], key=lambda shot: abs(shot[0] - 45))
                        arrows, item = training_menu_pixels(closed, Path(path))
                        if label == "4x3":
                            training_item = item
                        # Equal 1920-texel grids agree; at 1x, the 4:3 640-to-480 filter drops the left edge below 225.
                        left_slack = 1 if label == "16x9" else 0
                        if (arrows or item is None or training_item is None
                                or not 0 <= training_item[0] - item[0] <= left_slack
                                or item[1] != training_item[1]):
                            failures.append(f"{name} {label}: {arrows} arrow pixels, item bounds {item}, 4:3 {training_item}")

    sweep("title", pads([(150, "START"), (320, "START")]), {(0, 0), (1, 0), (0x18, 0)}, 480,
          ("--slippi-menus", "off"))
    sweep("attract", pads([(150, "START")]), {(0x18, 1)}, 1300, ("--slippi-menus", "off"))
    art = root / "border.png"
    art.write_bytes(png())
    border_fill = b"\0\0\0" if sys.platform == "darwin" else b"\x38\x70\x90"
    sweep("border", pads([(150, "START"), (320, "START")]), {(0, 0), (1, 0)}, 480,
          ("--slippi-menus", "off"), fill=border_fill, border_art=art)
    sweep("no-contest-2", vs_menu + no_contest, {(1, 0), (2, 0), (2, 1), VS, RESULTS}, 2320,
          ("--match", "31:24:11"))
    sweep("no-contest-4", connect_four + vs_menu + no_contest, {VS, RESULTS}, 2320,
          ("--match", "31:24:11:8:13"))
    sweep("stock-2", "0\n0 p=2\n", {VS, RESULTS}, 1450,
          ("--boot-match", "--match", "31:24:11", "--record-native"), MELEE_TEST_CPU_FALL="155")
    sweep("stock-4", connect_four, {VS, RESULTS}, 1450,
          ("--boot-match", "--match", "31:24:11:8:13"), MELEE_TEST_CPU_FALL="155")
    sweep("teams-4", connect_four, {VS, RESULTS}, 1450,
          ("--boot-match", "--match", "31:24:11:8:13"),
          MELEE_TEST_CPU_FALL="155", MELEE_TEST_BOOT_MATCH_TEAMS="1")
    rules = vs_steps + [(570, "DU"), (620, "DU"), (690, "A"), (800, "DU"), (880, "A"),
                        *[(t, "DL") for t in range(990, 1270, 40)], (1360, "START")]
    css = re.sub(r"(?m)^\d+", lambda m: str(int(m[0]) + 790), CSS)
    timed = pads(rules) + css
    sweep("sudden-death", timed + "@scene 2:3\n160 p=2 sx=127\n310 p=2\n",
          {VS, (2, 3), RESULTS}, 6700, ("--match", "31:24:11"),
          checkpoints=(("additional-rules", 925),), MELEE_TEST_VS_STAGE="31")
    sweep("stock-timeout", timed + "@match\n200 p=2 sx=127\n450 p=2\n", {VS, RESULTS}, 6250,
          ("--match", "31:24:11"), MELEE_TEST_VS_STAGE="31")
    for name, kind in (("time", "0"), ("coin", "2"), ("bonus", "3")):
        sweep(name, "0\n0 p=2\n", {VS, RESULTS}, 1320, ("--boot-match", "--match", "31:24:11"),
              MELEE_TEST_BOOT_TIMED_KIND=kind, MELEE_TEST_CPU_FALL="155")
    sweep("vs-submenus", pads(vs_steps + [(570, "DU"), (620, "A"), (810, "B"), (960, "DU"),
                                          (1020, "A"), (1170, "B"), (1310, "DU"), (1380, "A")]),
          {(1, 0)}, 1550, checkpoints=(("name-entry", 760), ("rules", 1120), ("special", 1480)))
    sweep("name-keyboard", pads(vs_steps + [(570, "DU"), (620, "A"), (780, "A")]),
          {(1, 0)}, 1010, checkpoints=(("keyboard", 950),))
    sweep("options", pads(vs_steps[:3] + [(475, "DD"), (540, "DD"), (610, "A"), (750, "A"), (880, "B"),
                                         (990, "DD"), (1060, "A"), (1190, "B"), (1300, "DD"), (1370, "A"),
                                         (1510, "B"), (1630, "DD"), (1700, "A")]),
          {(1, 0)}, 1850,
          checkpoints=(("options", 690), ("rumble", 825), ("sound", 1130), ("display", 1450), ("codes", 1780)))
    mods = vs_steps[:3] + [(470, "DD"), (560, "A")]
    sweep("mods", pads(mods + [(680, "A"), (810, "A")]), {(1, 0), (0x0B, 0)}, 1240,
          checkpoints=(("mods-main", 630), ("browse", 750), ("category", 1080)))
    sweep("mods-manage", pads(mods + [(680, "DD"), (740, "A"), (870, "A")]),
          {(1, 0), (0x0B, 0)}, 1200, checkpoints=(("manage", 810), ("category", 1100)))
    port = port_base(80)
    online = dict(ONLINE_MODES, Party=(pads([(75, "DD"), (100, "A")]), {"MELEE_TEST_PARTY_CSS": "1"}))
    for mode, (script, preview) in online.items():
        sweep(mode.lower(), script, {(8, 0)}, 460,
              ("--resume", "online", "--local-peer", f"0:{port}:127.0.0.1:{port + 1}"), **preview)
    trophies = [(150, "START"), (320, "START"), (450, "DD"), (520, "DD"), (600, "A")]
    retail = ("--slippi-menus", "off", "--vanilla-game")
    sweep("trophies", pads(trophies + [(760, "A")]), {(0x0B, 0)}, 1030, retail)
    sweep("lottery", pads(trophies + [(740, "DD"), (810, "A")]), {(0x0C, 0)}, 1090, retail)
    sweep("collection", pads(trophies + [(740, "DU"), (810, "A")]), {(0x0D, 0)}, 1090, retail)
    training = pads(vs_steps[:2] + [(410, "A"), (550, "DU"), (620, "A"), (810, "A"),
                                     (930, "START"), (1200, "A"), (1530, "START")])
    sweep("training", training + "@scene 0x1C:2\n" + pads([(145, "START")]),
          {(0x1C, 0), (0x1C, 1), (0x1C, 2)}, 1950, checkpoints=(("lab-pause", 1840),),
          MELEE_TEST_CSS_CHAR="2", MELEE_TEST_PRACTICE_TOOLS="0A")
    sweep("single-player", pads(vs_steps[:2] + [(410, "A"), (560, "A"), (740, "B"),
                                                (875, "DD"), (950, "DD"), (1025, "DD"), (1100, "A"),
                                                (1270, "B"), (1390, "DU"), (1470, "DU"), (1540, "A")]),
          {(1, 0)}, 1720,
          checkpoints=(("one-player", 495), ("regular", 640), ("stadium", 1190), ("events", 1640)))
    sweep("data", pads(vs_steps[:3] + [(475, "DD"), (540, "DD"), (610, "DD"), (690, "A"),
                                      (880, "DU"), (950, "DU"), (1030, "A"), (1170, "A")]),
          {(1, 0)}, 1330, checkpoints=(("data", 820), ("records-menu", 1100), ("records-versus", 1270)))
    sweep("tournament", pads(vs_steps + [(570, "DD"), (640, "A")]), {(0x1B, 0)}, 1000)
    replay, = (root / "stock-2/4x3/Replays").rglob("*.slp")
    sweep("watch", "0\n", {(0x0E, 1)}, 550, ("--replay", str(replay), "--threaded-renderer", "--pc-settings"),
          checkpoints=(("watch-overlay", 289),), MELEE_TEST_REPLAY_CONTROLS="pause@165:230")
    if archive:
        archive.writestr("checks.txt", "\n".join(checks + failures) + "\n")
    print("\n".join(checks))
    assert not failures, "\n".join(failures)
    return 0


def main(exe):
    with tempfile.TemporaryDirectory(prefix="mu_wide_scenes_") as temp:
        root = Path(temp)
        artifacts = os.environ.get("MU_GAME_ARTIFACTS")
        with (ZipFile(Path(artifacts) / "widescreen-scenes.zip", "w", compression=ZIP_DEFLATED, compresslevel=1)
              if artifacts else nullcontext()) as archive:
            return check(exe, root, archive)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
