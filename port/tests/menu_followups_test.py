"""Check menu post pictures, the checklist and custom CSS loops on a local catalog."""
# SPDX-License-Identifier: GPL-2.0-or-later
from pathlib import Path
import os
import struct
import subprocess
import sys
import tempfile

from menu_archive_behavior_test import BROWSE, Fixture, ordered
from menu_archive_site import site
from menu_parts_direct_test import CSS, EXTRACT_TIMEOUT, install
from css_shield_picker_test import png
from frame_replay_test import read_ppm
from game_launch import require_disc
from companion_texture_diagnostic import read_disc_file


def animation_post(retail):
    content = bytearray(retail)
    # Retail's background has transform animations authored to be restarted by
    # the scene. Give the mod its own 221-frame loop, past the game's 200 reset.
    pending = [0x4f08]  # background AnimJoint
    while pending:
        joint = pending.pop()
        child, sibling, anim = struct.unpack_from(">3I", content, 32 + joint)
        pending.extend(node for node in (child, sibling) if node)
        if anim:
            flags, end = struct.unpack_from(">If", content, 32 + anim)
            assert end == 200
            struct.pack_into(">If", content, 32 + anim, flags | (1 << 29), 221)
    content[32 + 0x5120:36 + 0x5120] = b"\x11\x20\x91\xff"
    return content


def icon_palette_post(retail, changed):
    post = bytearray(retail)
    start, color, sample = (32 + at for at in (0x17fe0, 0x18de0, 0x1823b))
    low, high = 46, 81
    assert struct.unpack_from(">H", retail, color + 2 * low) == (0xa060,)
    assert struct.unpack_from(">H", retail, color + 2 * high) == (0xa460,)
    assert retail[sample:sample + changed] == bytes([low]) * changed
    # Swap two neighboring RGB5A3 palette colors and their C8 indices. Then let
    # the re-encode round one sample up, or deliberately tint two adjacent samples.
    table = bytes.maketrans(bytes([low, high]), bytes([high, low]))
    post[start:start + 64 * 56] = retail[start:start + 64 * 56].translate(table)
    struct.pack_into(">H", post, color + 2 * low, 0xa460)
    struct.pack_into(">H", post, color + 2 * high, 0xa060)
    post[sample:sample + changed] = bytes([low]) * changed
    return post


def check_parts(retail, extractor, root):
    shifted = bytearray(retail)
    for joint in (0x35a3a8, 0x35a5a8, 0x35a7a8, 0x35a9a8):
        at = 32 + joint + 0x2c
        assert struct.unpack_from(">ff", retail, at) == (0.0, 0.0)
        struct.pack_into(">ff", shifted, at, -0.125, -0.125)
    noise = icon_palette_post(animation_post(retail), 1)
    for tag, post, expected in (("palette-noise", noise, {"css-bg"}),
                                ("small-recolor", icon_palette_post(retail, 2), {"icons"}),
                                ("closed-alignment", shifted, {"doors"})):
        folder = root / tag
        folder.mkdir()
        (folder / "retail").write_bytes(retail)
        (folder / "post").write_bytes(post)
        subprocess.run([extractor, CSS, str(folder / "retail"), str(folder / "post"), str(folder)],
                       check=True, timeout=EXTRACT_TIMEOUT)
        actual = {p.name for p in folder.iterdir()} - {"retail", "post"}
        assert actual == expected, (tag, actual, expected)
        print(f"{tag}: offered {', '.join(sorted(actual))}")


def background_edge(path):
    width, height, pixels = read_ppm(path)
    assert height == 480 and width >= 640
    # The menu is centered at either aspect. This strip has no icons, hand or lettering.
    left = (width - 640) // 2
    return b"".join(pixels[3 * (width * y + left):3 * (width * y + left + 27)] for y in range(120, 248))


def loop_frames(fixture, extractor, shots):
    retail, post = (fixture.root / name for name in ("retail", "post"))
    retail.write_bytes(fixture.clean)
    post.write_bytes(animation_post(fixture.clean))
    subprocess.run([extractor, CSS, str(retail), str(post), str(fixture.root)], check=True, timeout=EXTRACT_TIMEOUT)
    seed = fixture.root / "background"
    seed.mkdir()
    install(seed, [(101, CSS, {"css-bg": (fixture.root / "css-bg").read_bytes()})])
    for aspect, width in (("4:3", 640), ("16:9", 854)):
        label = "vulkan-" + aspect.replace(":", "-")
        log = fixture.run(label, frames=849, installed_parts=seed.name, capture=751,
                          window=f"{width}x480", shader_cache=fixture.root / "vulkan-shaders",
                          options=("--backend", "vulkan", "--aspect", aspect, "--capture-burst", "90"))
        assert "menu mods: applied Background on MnSlChr.usd" in log
        assert any("vulkan:" in line and "internal resolution EFB" in line for line in log.splitlines()), (
            label, "\n".join(line for line in log.splitlines() if "vulkan:" in line))
        frames = sorted((fixture.root / label).glob("screen_*.ppm"))
        assert len(frames) == 90 and read_ppm(frames[0])[:2] == (width, 480), (label, len(frames))
        # The CSS starts at 569. The old restart at 769 would already be moving
        # here. The authored 221-frame loop holds its last key until ~790.
        before, held, wrapped, later = (background_edge(frames[i - 751]) for i in (772, 784, 793, 818))
        assert before == held, f"{label}: the stock reset restarted the mod before its loop"
        assert len({held, wrapped, later}) == 3, f"{label}: the background did not resume after the loop"
        print(f"{label}: background held through the retail reset and moved after its 221-frame loop")
        png(shots / f"{label}-loop.png", *(frames[i - 751] for i in (784, 793, 818)))
        if aspect == "4:3":
            png(shots / "loopback-post.png", frames[0])


def gallery(fixture, shots):
    blue_space = icon_palette_post(animation_post(fixture.clean), 1)
    # Animated retail fighter slot 17 still uses its original frame. Change
    # only the resting TOBJ's image pointer to another icon of the same size.
    unchanged = icon_palette_post(fixture.clean, 1)
    struct.pack_into(">I", unchanged, 32 + 0x34d1dc + 0x4c, 0x34d324)
    struct.pack_into(">I", blue_space, 32 + 0x34d1dc + 0x4c, 0x34d324)
    browse = BROWSE + [(1100, "DD"), (1200, "A")]
    with site(blue_space, fixture.second, fixture.bad, gallery=True, unchanged=unchanged,
              screenshot=(shots / "loopback-post.png").read_bytes()) as (url, requests, _):
        log = fixture.run("first-a", browse, frames=1440, capture=1410, url=url)
        png(shots / "after-post.png", fixture.root / "first-a/screen.ppm")
        assert requests["/api/public/v1/mods/201", "", ""] and requests["/preview.png", "", ""], requests
        assert not requests["/files/101", "", ""], "viewing the screenshot downloaded the file"
        assert "card 101 offers" not in log
        assert "card 101 of mod 201: picture from" in log
        log = fixture.run("install-a", browse + [(1450, "A")], frames=1760, capture=1730, url=url)
        ordered(log, "Blue Space CSS fixture\" opened", "card 101 offers 1 menu parts")
        png(shots / "after-checklist.png", fixture.root / "install-a/screen.ppm")
        unchanged_row = BROWSE + [(t, "DD") for t in (1100, 1140, 1180, 1220)]
        log = fixture.run("unchanged", unchanged_row + [(1300, "A"), (1450, "A"), (1740, "A")],
                          frames=1800, capture=1770, url=url)
        assert "card 107 offers 0 menu parts\n" in log and "card 107 installed" not in log
        assert not (fixture.root / "unchanged/MenuMods/installed.json").exists()
        png(shots / "after-no-changes.png", fixture.root / "unchanged/screen.ppm")


def main():
    if sys.argv[1] == "--parts-only":
        with tempfile.TemporaryDirectory(prefix="mu-menu-parts-", dir=Path.cwd()) as folder:
            check_parts(read_disc_file(Path(sys.argv[2]), CSS), sys.argv[3], Path(folder))
        return 0
    disc = require_disc(sys.argv[1])
    if disc is None:
        return 77
    root = Path(tempfile.mkdtemp(prefix="mu-menu-followups-", dir=Path.cwd()))
    shots = Path(os.environ.get("MU_GAME_ARTIFACTS", root))
    shots.mkdir(exist_ok=True)
    fixture = Fixture(*(Path(arg).resolve() for arg in disc), root)
    check_parts(fixture.clean, sys.argv[2], root)
    loop_frames(fixture, sys.argv[2], shots)
    gallery(fixture, shots)
    return 0


if __name__ == "__main__":
    sys.exit(main())
