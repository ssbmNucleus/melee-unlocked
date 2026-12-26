"""Exercise the shield picker with real CSS scenes, game pads and the Vulkan renderer."""

import os
from collections import defaultdict
from pathlib import Path
import re
import struct
import sys
import tempfile
import zlib

import game_pace
from game_launch import ROOT, fresh_env, port_base, require_disc, shared_shader_dir, shared_sysgen_dir
from agent_launch import launch_agent
from vs_codes_test import CSS, ONLINE_MODES, VS

MODES = {**ONLINE_MODES, "Party": ("75 sy=-80\n81\n100 A\n106\n", {"MELEE_TEST_PARTY_CSS": "1"})}
MODE_INDEX = {mode: index for index, mode in enumerate(("Ranked", "Unranked", "Direct", "Teams", "Party"))}


def png(dest, *captures):
    images = []
    for ppm in captures:
        magic, size, maximum, data = ppm.read_bytes().split(b"\n", 3)
        assert (magic, maximum) == (b"P6", b"255")
        width, height = map(int, size.split())
        assert len(data) == 3 * width * height, f"incomplete capture: {ppm}"
        images.append((3 * width, height, data))
    assert len({height for _, height, _ in images}) == 1, "capture heights differ"

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    rows = b"".join(b"\0" + b"".join(data[y * stride:(y + 1) * stride] for stride, _, data in images)
                    for y in range(height))
    dest.write_bytes(b"\x89PNG\r\n\x1a\n" +
                     chunk(b"IHDR", struct.pack(">IIBBBBB", sum(stride for stride, _, _ in images) // 3,
                                               height, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))

def pulse(frame, buttons, players, duration=6):
    return "".join(f"{frame} p={p} {buttons}\n" for p in players) + "".join(
        f"{frame + duration} p={p}\n" for p in players)


def run_case(exe, iso, dll, root, artifacts, name, width, aspect, scale, mode=None, pictures=False):
    run = root / name
    run.mkdir()
    fixture = {}
    script = (MODES[mode][0] + CSS) if mode else ("0 p=4\n" + VS + "0 p=4\n")
    if mode:
        fixture.update(MODES[mode][1])
        script += pulse(90, "A", (1,))
        script += pulse(125, "A L", (1,))  # real name-plate hit test
        script += pulse(160, "X", (1,)) + pulse(175, "A", (1,))
        script += pulse(195, "A L", (1,)) + pulse(220, "R", (1,)) + pulse(240, "R", (1,))
        script += pulse(270, "sx=-90", (1,), 23) + pulse(305, "A", (1,))
    else:
        pads = (1, 2, 3, 4)
        others = (2, 3, 4)
        script = "0 p=2\n0 p=3\n" + script + "0 p=2\n0 p=3\n"
        script += pulse(90, "A", pads)
        script += pulse(125, "A L", (1,))
        if pictures:
            script += pulse(145, "sx=-100", (1,), 8)
        script += pulse(159, "B", (1,))
        script += pulse(185, "A L", pads) + pulse(202, "sy=-100", pads, 23)
        script += pulse(232, "A R", (1,))
        script += pulse(250, "sx=80 sy=50", (1,), 22) + pulse(277, "R", (1,))
        script += pulse(286, "sx=-80", (1,), 7) + pulse(298, "R", (1,))
        script += pulse(308, "sx=85", (1,), 23)
        script += pulse(337, "B", others) + pulse(347, "B", (1,))
        # The editor owns the screen. The other players' lists stay where they were.
        for player in others:
            start = 360 + (player - 2) * 28
            script += pulse(start, "A R", (player,)) + pulse(start + 9, "X", (player,), 3)
            script += pulse(start + 16, "B", (player,))
        script += pulse(442, "sx=75", (1, 4), 10)
    settings = run / "settings.ini"
    settings.write_text(f"discordon 0\ncommunity_codes {('E0000' if mode else '2000000')}\n"
                        f"aspect_ratio {aspect}\ntruewscustomw 21\ntruewscustomh 9\n", encoding="ascii")
    (run / "input.txt").write_text(script, encoding="ascii")
    if not mode:
        fixture["MELEE_TEST_NAMETAGS"] = "7"
    port = port_base(80)
    env = fresh_env(MELEE_AGENT_COPY="1", MELEE_GAME_DLL=str(dll), MELEE_NO_GC_ADAPTER="1",
                    MELEE_TEST_SHIELD_PICKER="1", MELEE_TEST_CSS_CHAR="2,8,9,12",
                    MELEE_TEST_MM_HOST=f"127.0.0.1:{port}",
                    MELEE_TEST_MOD_BROWSER_API=f"http://127.0.0.1:{port + 1}/api/public/v1",
                    MELEE_TEST_LOBBY_API=f"http://127.0.0.1:{port + 2}", **fixture)
    frames = 580 if mode else 460
    pace = game_pace.time_scale() if mode is None and os.name == "nt" else 1.0
    args = ["--load-settings", "--pc-settings", "--script", str(run / "input.txt"), "--backend", "vulkan",
            "--window", f"{width}x720", "--scale", str(scale), "--frames", str(frames),
            "--sys-dir", str(ROOT / "port/slippi_sys"), "--sysgen-data-dir", str(shared_sysgen_dir(run / "sysgen")),
            "--shader-cache", str(shared_shader_dir(run / "shaders")), "--card-dir", str(run / "card"),
            "--replay-dir", str(run / "replays")]
    if mode:
        args += ["--resume", "online", "--local-peer", f"0:{port + 3}:127.0.0.1:{port + 4}"]
    if pictures:
        args += ["--capture", str(run / "screen.ppm"), "--capture-frame", "312"]
    with launch_agent(exe, iso, run, timeout=85, cwd=run, env=game_pace.scaled_env(env, pace), extra=args) as game:
        status = game.wait()
        assert not game.timed_out and status == 0, (run / "log.txt").read_text(errors="replace")[-2500:]
    log = (run / "port.log").read_text(errors="replace")
    game_pace.check_pace(log, pace, frames, name)
    evidence = "\n".join(line for line in log.splitlines()
                         if any(msg in line.lower() for msg in ("shield test", "scene: major", "vulkan:", "settings:", "efb")))
    saved = settings.read_text(encoding="ascii")
    evidence += "\n" + "\n".join(line for line in saved.splitlines() if line.startswith("shield_color"))
    (artifacts / f"{name}.log").write_text(evidence, encoding="utf-8")
    if pictures:
        png(artifacts / f"{name}.png", run / "screen.ppm")
        verify_picture(run / "screen.ppm", evidence, mode is not None)
    assert re.search(rf"internal resolution (?:EFB )?x{scale}\b", evidence, re.I), f"{name}: wrong rendering resolution"
    assert f"window {width}x720" in evidence and f"aspect_ratio {aspect}\n" in saved, (
        f"{name}: wrong window or configured aspect")
    assert f"shield test scene: mode {MODE_INDEX.get(mode, -1)}, aspect 0.0000" in evidence, (
        f"{name}: CSS did not use its authored camera")
    return evidence, saved


def verify_picture(capture, evidence, online):
    # These menu captures are 720 pixels tall, with a centered 960-pixel camera.
    _, size, _, pixels = capture.read_bytes().split(b"\n", 3)
    width, height = map(int, size.split())
    assert height == 720

    def pixel(x, y):
        start = 3 * (y * width + (width - 960) // 2 + x)
        return pixels[start:start + 3]

    colors = ("F25959", "6666FF", "FFBF40", "4DE64D", "4DE6E6", "F259F2")
    for x, color in zip((613, 657, 700, 744, 787, 831), colors):
        assert pixel(x, 519) == bytes.fromhex(color), f"{capture}: missing {color} preset"
    if not online:
        # The custom color is on the red slider. A bare "Red" ends before x=175.
        assert any(pixel(x, y) == b"\xff\xdd\x52" for y in range(134, 155) for x in range(175, 290)), (
            f"{capture}: missing channel qualifier in the heading")
    # Before the first channel adjustment the live emblem must have the field's exact tint.
    first = re.search(r"shield test edit 0 2 (\d+) (\d+) (\d+)", evidence)
    assert online or first, "no RGB channel edit"
    tint = bytes.fromhex(colors[0]) if online else bytes(map(int, first.groups()))
    count = sum(pixel(x, y) == tint for y in range(365, 449) for x in range(530, 622))
    assert count > 500, f"{capture}: missing tinted emblem ({count} pixels)"


def rows_of(sample):
    by_y = defaultdict(list)
    for glyph in sample["glyph"]:
        by_y[glyph[1]].append(glyph[:4])
    return [by_y[y] for y in sorted(by_y)]


def verify(name, evidence, settings, online):
    samples = defaultdict(lambda: defaultdict(dict))
    edits = defaultdict(list)
    for kind, frame, port, numbers in re.findall(r"shield test (\w+) (\d+) (\d+) ([^\r\n]+)", evidence):
        if kind == "edit":
            edits[int(frame)].append((int(port), tuple(map(int, numbers.split()))))
            continue
        sample = samples[int(port)][int(frame)]
        values = tuple(map(float, numbers.split()))
        if kind == "glyph":
            sample.setdefault(kind, []).append(values)
        else:
            sample[kind] = values
    for port in ((0,) if online else range(4)):
        sequence = samples[port]
        label = f"{name}, P{port + 1}"
        plates = {sample["plate"] for sample in sequence.values() if "plate" in sample}
        assert len(plates) == 1, f"{label}: the name plate moved"
        if online:
            assert all("box" not in s for s in sequence.values()), f"{label}: online opened a tag list"
            continue
        native = [s for s in sequence.values() if "box" in s and "glyph" in s]
        assert native, f"{label}: name list did not open"
        rows = rows_of(native[0])
        assert [len(row) for row in rows[1:]] == [1, 2, 3, 4, 1, 2, 4], f"{label}: mixed names did not draw"
        assert len({row[0][0] for row in rows[1:]}) == 1, f"{label}: native names aren't left-aligned"
        assert native[0]["box"][-2:] == (0, 1), f"{label}: missing native down arrow"
        assert any(s["box"][4:] == (-64, 1, 0) for s in native), f"{label}: no last row"
        assert max(sequence) > max(f for f, s in sequence.items() if "box" in s), f"{label}: list stayed open"
        assert edits[port], f"{label}: A did not open the editor"
    changes = edits[4 if online else 0]
    reds = [rgb for section, rgb in changes if section == 2]
    assert len(set(reds)) >= 3, f"{name}: held RGB adjustment did not repeat"
    assert reds[-1][1:] == reds[0][1:] and (reds[-1][0] < reds[0][0] if online else reds[-1][0] > reds[0][0]), (
        f"{name}: horizontal adjustment changed the wrong channel {reds[0]} to {reds[-1]}")
    if online:
        assert reds[0] == (0xF2, 0x59, 0x59), f"{name}: Red did not survive reopening"
        color = "".join(f"{component:02X}" for component in reds[-1])
        assert f"shield_color_online {color}\n" in settings, f"{name}: Custom was not saved online"
    else:
        for section in (0, 1):
            assert len({c for i, c in changes if i == section}) > 3, f"{name}: field or brightness did not change"
        assert not re.search(r"^shield_colorp[1-4] (?!-\s)", settings, re.M), f"{name}: cancel saved a color"
        for port in (0, 3):
            positions = [s["hand"][0] for s in samples[port].values() if "hand" in s]
            assert positions[-1] > positions[-5] + 5, f"{name}: B left P{port + 1}'s hand confined"
    print(f"{name}: full-screen shield controls and {'save' if online else 'cancel'} checked", flush=True)


def main():
    fixture = require_disc(sys.argv[1])
    if fixture is None:
        return 77
    exe, iso, dll = fixture
    issues = []
    with tempfile.TemporaryDirectory(prefix="mu-css-shield-") as directory:
        root = Path(directory)
        artifacts = Path(os.environ.get("MU_GAME_ARTIFACTS", root / "artifacts"))
        artifacts.mkdir(exist_ok=True)
        for ratio, width, mode in (("4x3", 960, 1), ("16x9", 1280, 2), ("16x10", 1152, 3), ("21x9", 1680, 5)):
            for scale in (1, 3):
                name = f"vs-{ratio}-{scale}x"
                try:
                    verify(name, *run_case(exe, iso, dll, root, artifacts, name, width, mode, scale,
                                           pictures=ratio != "16x10" and scale == 3), online=False)
                except AssertionError as error:
                    issues.append(str(error))
        for mode in MODES:
            try:
                verify(mode, *run_case(exe, iso, dll, root, artifacts, mode, 1280, 2, 3,
                                       mode=mode, pictures=mode == "Direct"), online=True)
            except AssertionError as error:
                issues.append(str(error))
    for issue in issues:
        print(issue, flush=True)
    return bool(issues)


if __name__ == "__main__":
    sys.exit(main())
